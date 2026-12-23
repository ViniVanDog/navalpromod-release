using System.Runtime.InteropServices;

namespace Promod.Installer;

// A file of the copy's own: a clone that shares the disk blocks until either
// side writes (Linux FICLONE: btrfs, XFS, bcachefs and the like), else a
// plain copy. Unlike a hard link, a clone is a second file: Steam rewriting
// its own one never reaches the copy. On Windows, File.Copy is the copy
// (Windows 11 clones by itself on ReFS and Dev Drives).
internal static class FileClone
{
    // Whether a clone has worked on this disk (null: not tried yet). After one
    // refusal the rest are copied without asking again.
    private static bool? cloneWorks;

    public static bool Clones => cloneWorks == true;

    // Makes `destination` (which must not exist) a file of its own with the
    // content of `source`. Returns true when it was a clone.
    public static bool Make(string source, string destination)
    {
        if (!OperatingSystem.IsWindows() && cloneWorks != false)
        {
            if (TryClone(source, destination))
            {
                cloneWorks = true;
                File.SetLastWriteTimeUtc(destination, File.GetLastWriteTimeUtc(source));
                Progress.Copied(new FileInfo(source).Length);
                return true;
            }
            cloneWorks ??= false;
        }
        try { Copy(source, destination); }
        catch (Exception failure) when (failure is IOException or UnauthorizedAccessException)
        {
            // A full disk leaves part of the file: it must not stay as if whole.
            try { File.Delete(destination); } catch (Exception error) when (error is IOException or UnauthorizedAccessException) { }
            throw;
        }
        var attributes = File.GetAttributes(destination);
        if ((attributes & FileAttributes.ReadOnly) != 0) File.SetAttributes(destination, attributes & ~FileAttributes.ReadOnly);
        File.SetLastWriteTimeUtc(destination, File.GetLastWriteTimeUtc(source));   // Repair compares size and time
        return false;
    }

    // File.Copy, telling Progress how far it is inside a file. On Windows it
    // is the same system call, so ReFS and Dev Drives still clone. Wine never
    // reports progress from it (an update on Linux runs there), so under Wine,
    // as on Linux, the file is copied here block by block.
    private static void Copy(string source, string destination)
    {
        if (OperatingSystem.IsWindows() && !UnderWine)
        {
            long told = 0;
            CopyProgress progress = (_, transferred, _, _, _, _, _, _, _) =>
            {
                Progress.Copied(transferred - told);
                told = transferred;
                return 0;   // PROGRESS_CONTINUE
            };
            int cancel = 0;
            if (!CopyFileEx(Long(source), Long(destination), progress, IntPtr.Zero, ref cancel, CopyFailIfExists))
            {
                int code = Marshal.GetLastWin32Error();
                string message = new System.ComponentModel.Win32Exception(code).Message + " (" + destination + ")";
                if (code == ErrorAccessDenied) throw new UnauthorizedAccessException(message);
                throw new IOException(message, unchecked((int)0x80070000) | code);
            }
            GC.KeepAlive(progress);
            Progress.Copied(new FileInfo(source).Length - told);   // whatever the system did not report
            return;
        }
        using var from = new FileStream(source, FileMode.Open, FileAccess.Read, FileShare.Read, 1);
        var options = new FileStreamOptions { Mode = FileMode.CreateNew, Access = FileAccess.Write, BufferSize = 0 };
        if (!OperatingSystem.IsWindows()) options.UnixCreateMode = File.GetUnixFileMode(source) | UnixFileMode.UserWrite;
        using (var to = new FileStream(destination, options))
        {
            byte[] block = new byte[4 << 20];
            for (int read; (read = from.Read(block, 0, block.Length)) > 0;)
            {
                to.Write(block, 0, read);
                Progress.Copied(read);
            }
        }
    }

    private static readonly bool UnderWine = OperatingSystem.IsWindows()
        && NativeLibrary.TryLoad("ntdll.dll", out IntPtr ntdll) && NativeLibrary.TryGetExport(ntdll, "wine_get_version", out _);

    // A path of 260 characters or more needs the long form.
    private static string Long(string path)
    {
        path = Path.GetFullPath(path);
        if (path.Length < 248 || path.StartsWith(@"\\?\", StringComparison.Ordinal)) return path;
        return path.StartsWith(@"\\", StringComparison.Ordinal) ? @"\\?\UNC\" + path[2..] : @"\\?\" + path;
    }

    private const int CopyFailIfExists = 1, ErrorAccessDenied = 5;

    private delegate int CopyProgress(long size, long transferred, long streamSize, long streamTransferred, uint stream, uint reason,
                                      IntPtr source, IntPtr destination, IntPtr data);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true, EntryPoint = "CopyFileExW")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CopyFileEx(string source, string destination, CopyProgress progress, IntPtr data, ref int cancel, int flags);

    // Replaces `file` with a file of its own holding `source`'s content: written
    // beside it and renamed over it, so a failure leaves the old file.
    public static bool Replace(string source, string file)
    {
        string fresh = file + ".promod-new";
        if (File.Exists(fresh)) File.Delete(fresh);
        bool cloned = Make(source, fresh);
        File.Move(fresh, file, true);
        return cloned;
    }

    // For tests: forget what this disk did.
    public static void Reset() => cloneWorks = null;

    private const int OpenReadOnly = 0, OpenWriteOnly = 1, OpenCreate = 0x40, OpenExclusive = 0x80;
    private const ulong Ficlone = 0x40049409;   // _IOW(0x94, 9, int)

    private static bool TryClone(string source, string destination)
    {
        int from = -1, to = -1;
        bool done = false;
        try
        {
            from = Open(source, OpenReadOnly, 0);
            if (from < 0) return false;
            to = Open(destination, OpenWriteOnly | OpenCreate | OpenExclusive, Convert.ToInt32("644", 8));
            if (to < 0) return false;
            done = Ioctl(to, Ficlone, from) == 0;
            return done;
        }
        catch (Exception error) when (error is DllNotFoundException or EntryPointNotFoundException) { return false; }
        finally
        {
            if (from >= 0) Close(from);
            if (to >= 0) Close(to);
            if (!done && to >= 0) File.Delete(destination);   // an empty file the clone could not fill
        }
    }

    [DllImport("libc", SetLastError = true, EntryPoint = "open")]
    private static extern int Open(string path, int flags, int mode);

    [DllImport("libc", SetLastError = true, EntryPoint = "ioctl")]
    private static extern int Ioctl(int descriptor, ulong request, int source);

    [DllImport("libc", SetLastError = true, EntryPoint = "close")]
    private static extern int Close(int descriptor);
}
