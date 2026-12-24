# Invariants for vstore
1. No partial or corrupted read: get/restore never returns a version whose checksum fails.
2. Manifest safety: a manifest only references a blob whose bytes were written and fsynced.
3. Safe replacement: updates write to tmp/, fsync(fd), rename(), and fsync(parent_dir) instead of overwriting in place.
4. Bounded recovery: recover removes orphan tmp files and rolls back to the latest verified version.
5. Sandbox isolation: all paths must resolve strictly inside --store-dir.
