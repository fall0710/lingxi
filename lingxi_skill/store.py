import json
import sqlite3
import uuid
from contextlib import contextmanager
from pathlib import Path

from .contract import parse, require


SCHEMA = """
CREATE TABLE IF NOT EXISTS skills (
    id TEXT PRIMARY KEY, name TEXT NOT NULL, version INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS skill_versions (
    skill_id TEXT NOT NULL REFERENCES skills(id), version INTEGER NOT NULL, document TEXT NOT NULL,
    PRIMARY KEY (skill_id, version)
);
CREATE TABLE IF NOT EXISTS skill_runs (
    id TEXT PRIMARY KEY, skill_id TEXT NOT NULL, version INTEGER NOT NULL, snapshot TEXT NOT NULL,
    FOREIGN KEY (skill_id, version) REFERENCES skill_versions(skill_id, version)
);
CREATE TABLE IF NOT EXISTS skill_dispatches (
    run_id TEXT NOT NULL REFERENCES skill_runs(id), step TEXT NOT NULL, visit INTEGER NOT NULL,
    status TEXT NOT NULL, PRIMARY KEY (run_id, step, visit)
);
"""


class SkillStore:
    def __init__(self, path):
        self.path = Path(path)
        self.path.parent.mkdir(parents=True, exist_ok=True)
        with self.db() as connection:
            connection.execute("PRAGMA journal_mode=WAL")
            connection.executescript(SCHEMA)

    @contextmanager
    def db(self):
        connection = sqlite3.connect(self.path, timeout=8)
        connection.row_factory = sqlite3.Row
        connection.execute("PRAGMA foreign_keys=ON")
        try:
            with connection:
                yield connection
        finally:
            connection.close()

    def close(self):
        pass

    def save(self, text, skill_id=None, confirm_defaults=False):
        document = parse(text)
        normalized = json.dumps(document, ensure_ascii=False, indent=2)
        with self.db() as connection:
            connection.execute("BEGIN IMMEDIATE")
            old_defaults = {}
            version = 1
            if skill_id:
                row = connection.execute("SELECT skills.version,document FROM skills JOIN skill_versions"
                    " ON skills.id=skill_versions.skill_id AND skills.version=skill_versions.version"
                    " WHERE skills.id=?", (skill_id,)).fetchone()
                require(row is not None, "Skill 已不存在")
                version = row["version"] + 1
                old_defaults = {field["id"]: field["default"] for field in json.loads(row["document"])["fields"] if "default" in field}
            changed = any("default" in field and old_defaults.get(field["id"]) != field["default"] for field in document["fields"])
            require(not changed or confirm_defaults is True, "新增或修改默认值前需要明确确认")
            if skill_id:
                connection.execute("UPDATE skills SET name=?,version=? WHERE id=?", (document["name"], version, skill_id))
            else:
                skill_id = str(uuid.uuid4())
                connection.execute("INSERT INTO skills VALUES(?,?,?)", (skill_id, document["name"], version))
            connection.execute("INSERT INTO skill_versions VALUES(?,?,?)", (skill_id, version, normalized))
        return {"id": skill_id, "name": document["name"], "version": version, "document": normalized}

    def skills(self):
        with self.db() as connection:
            rows = connection.execute("SELECT id,name,skills.version,document FROM skills JOIN skill_versions"
                " ON skills.id=skill_versions.skill_id AND skills.version=skill_versions.version ORDER BY name")
            return [dict(row) for row in rows]

    def new_run(self, skill):
        run = {"id": str(uuid.uuid4()), "skillName": skill["name"], "version": skill["version"],
               "status": "running", "step": "", "review": {}, "message": "正在准备运行"}
        with self.db() as connection:
            connection.execute("INSERT INTO skill_runs VALUES(?,?,?,?)", (run["id"], skill["id"], skill["version"], json.dumps(run)))
        return run

    def run(self, run_id):
        with self.db() as connection:
            row = connection.execute("SELECT snapshot FROM skill_runs WHERE id=?", (run_id,)).fetchone()
            require(row is not None, "运行已不存在")
            return json.loads(row[0])

    def runs(self):
        with self.db() as connection:
            return [json.loads(row[0]) for row in connection.execute("SELECT snapshot FROM skill_runs ORDER BY rowid DESC LIMIT 300")]

    def snapshot(self, run_id, **updates):
        with self.db() as connection:
            connection.execute("BEGIN IMMEDIATE")
            row = connection.execute("SELECT snapshot FROM skill_runs WHERE id=?", (run_id,)).fetchone()
            require(row is not None, "运行已不存在")
            state = json.loads(row[0]) | updates
            connection.execute("UPDATE skill_runs SET snapshot=? WHERE id=?", (json.dumps(state), run_id))
            return state

    def dispatch(self, run_id, step, visit):
        with self.db() as connection:
            row = connection.execute("SELECT status FROM skill_dispatches WHERE run_id=? AND step=? AND visit=?",
                                     (run_id, step, visit)).fetchone()
            return row[0] if row else None

    def transition_dispatch(self, run_id, step, visit, previous, status):
        with self.db() as connection:
            if previous is None:
                cursor = connection.execute("INSERT OR IGNORE INTO skill_dispatches VALUES(?,?,?,?)", (run_id, step, visit, status))
            else:
                cursor = connection.execute("UPDATE skill_dispatches SET status=? WHERE run_id=? AND step=? AND visit=? AND status=?",
                                            (status, run_id, step, visit, previous))
            return cursor.rowcount == 1
