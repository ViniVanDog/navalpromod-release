# Reads a recording by proton_fd_trace.sh: at every thread exit, what Wine's first close() hit.
import re,sys,collections
ev=[];pend={};tg={}
for l in open(sys.argv[1],errors='replace'):
    m=re.match(r'(\d+)\s+(\d+\.\d+) (.*)',l)
    if not m: continue
    t,ts,c=int(m[1]),float(m[2]),m[3].strip()
    if c.endswith('<unfinished ...>'):
        pend[t]=c[:-16].strip()
        if c.startswith('exit'): ev.append((ts,t,'exit'))
        continue
    r=re.match(r'<\.\.\. \w+ resumed>\s*(.*)',c)
    if r: c=pend.pop(t,'')+r[1]
    if re.match(r'clone3?\(',c):
        k=re.search(r'= (\d+)(?: |$)',c)
        if k: tg[int(k[1])]=(tg.get(t,t) if 'CLONE_FILES' in c or 'CLONE_THREAD' in c else int(k[1]))
    ev.append((ts,t,c))
g=lambda t: tg.get(t,t)
by=collections.defaultdict(list)
for e in ev: by[e[1]].append(e)
opened=collections.defaultdict(list)      # (proc, fd) -> [(ts, tid, call)]
for ts,t,c in ev:
    if c.startswith('close') or c=='exit': continue
    fds=[]
    m=re.search(r'\[(\d+), (\d+)\]',c)
    if re.match('pipe|socketpair',c) and m: fds=[int(m[1]),int(m[2])]
    elif c.startswith('recvmsg'): fds=[int(x) for x in re.findall(r'cmsg_data=\[(\d+)\]',c)]
    elif not c.startswith('fcntl') or 'F_DUPFD' in c:
        m=re.search(r'= (\d+)(?: |$)',c); fds=[int(m[1])] if m else []
    for f in fds: opened[(g(t),f)].append((ts,t,c[:60]))
n=collections.Counter(); hits=[]; vals=collections.Counter(); never=0
for t,L in by.items():
    i=next((k for k,e in enumerate(L) if e[2].startswith('exit')),None)
    if i is None or i<5: continue
    five=[re.match(r'close\((-?\d+)\)\s*= (-?\d+)',e[2]) for e in L[i-5:i]]
    if not all(five): n['exit, not five closes']+=1; continue
    fd,res=int(five[0][1]),five[0][2]; vals[fd]+=1
    if fd==-1: n['first close(-1): harmless']+=1; continue
    ts=L[i-5][0]; o=[x for x in opened[(g(t),fd)] if x[0]<ts]
    if res=='-1':
        n['first close hits a number not open: EBADF']+=1; never+= not o
    else:
        own=o and o[-1][1]==t
        n['first close SUCCEEDS, opened by '+('itself' if own else 'ANOTHER thread' if o else 'unseen')]+=1
        hits.append((g(t),t,fd,o[-1] if o else None,ts))
    n['others of the five failing']+=sum(m[2]=='-1' for m in five[1:])
for k,v in n.items(): print(v,k)
print('never opened before in this process:',never); print('numbers:',vals.most_common(12))
for h in hits[:15]: print(h)
