"""Puts the packages of a GitHub release on Nexus Mods. Used by .github/workflows/nexus.yml, needs only Python.
python nexus.py <mod id> <version> <folder with the packages> <file with the release notes> [--publish]
Without --publish it only says what it would do. The API key comes from the environment variable NEXUSMODS_API_KEY.
API: https://api-docs.nexusmods.com"""
import json, os, re, sys, time, urllib.error, urllib.request
from pathlib import Path

API = os.environ.get("NEXUSMODS_API_BASE", "https://api.nexusmods.com/v3")
KEY = os.environ.get("NEXUSMODS_API_KEY", "").strip()
GAME = "gothic2"
# end of the package's name, how the file is called on Nexus
PACKAGES = (("-Gothic2-Archolos.zip", "for Archolos and Gothic II"), ("-Gothic1.zip", "for Gothic I"))


def ask(method, path, body=None):
    headers = {"Content-Type": "application/json", "User-Agent": "gothic-union-release"}
    if KEY: headers["apikey"] = KEY
    request = urllib.request.Request(API + path, json.dumps(body).encode() if body is not None else None, headers, method=method)
    try:
        with urllib.request.urlopen(request, timeout=60) as answer: return json.load(answer)["data"]
    except urllib.error.HTTPError as error:
        sys.exit(f"{method} {path}: {error.code} {error.read().decode(errors='replace')[:500]}")


def for_gothic1(name): return re.search(r"Gothic (I|1)\b", name) is not None


def changes(notes):
    """The list of the release notes as plain text. Without a list: its first paragraph"""
    plain = lambda t: re.sub(r"\[([^\]]+)\]\([^)]+\)", r"\1", re.sub(r"[*`]", "", t)).strip()
    points = [plain(line[2:]) for line in notes.splitlines() if line.startswith("- ")]
    return "\n".join(points or [plain(p) for p in re.split(r"\n\s*\n", notes) if p.strip()][:1])


def send(method, address, data, kind):
    """to the storage, at a signed address: it must not get the key"""
    try:
        with urllib.request.urlopen(urllib.request.Request(address, data, {"Content-Type": kind}, method=method), timeout=600) as answer:
            return answer.headers.get("ETag", "").strip('"')
    except urllib.error.HTTPError as error:
        sys.exit(f"storage, {method}: {error.code} " + " ".join(re.findall(r"<(?:Code|Message)>([^<]*)", error.read().decode(errors="replace"))))


def upload(package):
    """In parts, as the official action of Nexus Mods does it. The simple way (POST /uploads) was refused with 403"""
    data = package.read_bytes()
    session = ask("POST", "/uploads/multipart", {"filename": package.name, "size_bytes": str(len(data))})
    size, parts = int(session["part_size_bytes"]), ""
    for n, address in enumerate(session["part_presigned_urls"]):
        tag = send("PUT", address, data[n * size:(n + 1) * size], "application/octet-stream")
        parts += f"<Part><PartNumber>{n + 1}</PartNumber><ETag>{tag}</ETag></Part>"
    send("POST", session["complete_presigned_url"], f"<CompleteMultipartUpload>{parts}</CompleteMultipartUpload>".encode(), "application/xml")
    ask("POST", f"/uploads/{session['id']}/finalise")
    for _ in range(60):
        if ask("GET", f"/uploads/{session['id']}")["state"] == "available": return session["id"]
        time.sleep(float(os.environ.get("NEXUSMODS_WAIT", 5)))
    sys.exit(f"{package.name} is still being processed after five minutes")


def main():
    publish = "--publish" in sys.argv
    mod_id, version, folder, notes = [a for a in sys.argv[1:] if a != "--publish"]
    version = version.removeprefix("v")
    mod = ask("GET", f"/games/{GAME}/mods/{mod_id}")
    print(f"{mod['name']}: https://www.nexusmods.com/{GAME}/mods/{mod_id}")
    found = [(package, name) for end, name in PACKAGES for package in Path(folder).glob("*" + end)]
    if not found: sys.exit("the release has no packages")
    if not KEY:
        print("::warning::The secret NEXUSMODS_API_KEY is missing, so nothing was uploaded to Nexus Mods")
        return
    files = [f for f in ask("GET", f"/mods/{mod['id']}/files")["mod_files"] if f["is_active"]]
    done = 0
    for package, name in found:
        # the new version belongs to the file that is already there for the same games
        same = sorted((f for f in files if for_gothic1(f["name"]) == for_gothic1(name)), key=lambda f: f["last_file_uploaded_at"] or "")
        title = f"{package.name.split('-')[0]} {version} {name}"
        if same and any(v["version"] == version for v in ask("GET", f"/mod-files/{same[-1]['id']}/versions")["versions"]):
            print(f"{title}: already there")
            continue
        print(f"{title}: {'new version of ' + same[-1]['name'] if same else 'new file'}{'' if publish else ' (not uploaded, this is a test)'}")
        if not publish: continue
        first = not for_gothic1(name)
        body = dict(upload_id=upload(package), name=title, version=version, file_category="main", primary_mod_manager_download=first, update_mod_version=first)
        if same: ask("POST", f"/mod-files/{same[-1]['id']}/versions", dict(body, archive_existing_file=True))
        else: ask("POST", "/mod-files", dict(body, mod_id=mod["id"], allow_mod_manager_download=True, show_requirements_pop_up=False))
        done += 1
    # it would be added once more each time
    if done: ask("POST", f"/mods/{mod['id']}/changelogs", {"version": version, "changelog": changes(Path(notes).read_text(encoding="utf-8"))})
    print(f"{done} uploaded")


if __name__ == "__main__": main()
