BEGIN TRANSACTION;
CREATE TABLE career_awards (
        battle TEXT NOT NULL, id TEXT NOT NULL, xp INTEGER NOT NULL,
        before_xp INTEGER NOT NULL, after_xp INTEGER NOT NULL,
        PRIMARY KEY(battle,id));
INSERT INTO "career_awards" VALUES('8429af56cb14250c4521e4ee','human:key:34a9ede3c43155cddccbf6ccb840b596',0,0,0);
INSERT INTO "career_awards" VALUES('8429af56cb14250c4521e4ee','human:key:acc49972781ccb0df20344cc54f3df67',0,0,0);
INSERT INTO "career_awards" VALUES('d2551753e5c477f0a1466ab5','human:key:34a9ede3c43155cddccbf6ccb840b596',0,0,0);
INSERT INTO "career_awards" VALUES('d2551753e5c477f0a1466ab5','human:key:acc49972781ccb0df20344cc54f3df67',0,0,0);
CREATE TABLE career_stats (id TEXT PRIMARY KEY, value TEXT NOT NULL);
INSERT INTO "career_stats" VALUES('human:key:34a9ede3c43155cddccbf6ccb840b596','{"draws":0,"hullDamage":0,"kills":0,"losses":0,"rounds":2,"shipsLost":0,"wins":2}');
INSERT INTO "career_stats" VALUES('human:key:acc49972781ccb0df20344cc54f3df67','{"draws":0,"hullDamage":0,"kills":0,"losses":2,"rounds":2,"shipsLost":2,"wins":0}');
CREATE TABLE identities (
        id TEXT PRIMARY KEY, name TEXT NOT NULL, xp INTEGER NOT NULL DEFAULT 0, seen INTEGER NOT NULL DEFAULT 0);
INSERT INTO "identities" VALUES('human:key:34a9ede3c43155cddccbf6ccb840b596','Ana',0,1798103733);
INSERT INTO "identities" VALUES('human:key:acc49972781ccb0df20344cc54f3df67','Bea',0,1798103733);
INSERT INTO "identities" VALUES('human:key:03eac6cd056d7d161093ee9cf10f0b83','Cora',0,1798103779);
CREATE TABLE rotation (id INTEGER PRIMARY KEY CHECK(id=1), map_id TEXT);
CREATE TABLE rotation_state (id INTEGER PRIMARY KEY CHECK(id=1), value TEXT NOT NULL);
INSERT INTO "rotation_state" VALUES(1,'{"maps":{"coastal":"santos@coastal","frigates":"santos@frigates"},"mode":"frigates"}');
CREATE TABLE settlements (battle TEXT PRIMARY KEY);
INSERT INTO "settlements" VALUES('8429af56cb14250c4521e4ee');
INSERT INTO "settlements" VALUES('d2551753e5c477f0a1466ab5');
CREATE INDEX career_awards_id ON career_awards(id);
COMMIT;
