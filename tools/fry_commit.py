Import("env")
# Stamps the git commit the image was built from into the boot banner ("[boot] build version=.. commit=.."): FRY_GIT_COMMIT.
# `git rev-parse --short=12 HEAD`, plus "-dirty" when the working tree differs from HEAD. Outside a git checkout (a source archive) it is "unknown".
import subprocess


def _git(*args):
    try:
        return subprocess.check_output(("git",) + args, cwd=env.subst("$PROJECT_DIR"), stderr=subprocess.DEVNULL).decode().strip()
    except Exception:  # noqa: BLE001
        return ""


_sha = _git("rev-parse", "--short=12", "HEAD") or "unknown"
if _sha != "unknown" and _git("status", "--porcelain", "--untracked-files=no"):
    _sha += "-dirty"
env.Append(CPPDEFINES=[("FRY_GIT_COMMIT", env.StringifyMacro(_sha))])
print("fry_commit: FRY_GIT_COMMIT=%s" % _sha)
