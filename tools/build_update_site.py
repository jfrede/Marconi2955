#!/usr/bin/env python3
"""Puts the update page together: the files of web/, the released firmware images and their list.

    build_update_site.py OUTPUT_DIR [--repository OWNER/NAME]

The images come from the project's GitHub releases. They have to lie beside the page, because GitHub does not
let a page of another address read them. GITHUB_TOKEN in the environment raises GitHub's limit on requests.
An image is named marconi<model>_<version>.uf2, such as marconi2955_1.1.2.uf2 or, later, marconi2955R_1.2.0.uf2.
No further packages. The workflow .github/workflows/pages.yml runs this.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import urllib.request

WEB = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "web")
API = "https://api.github.com"
IMAGE_NAME = re.compile(r"marconi(2955[A-Z]*)_(\d+(?:\.\d+)+)\.uf2")


def get(url, accept):
    request = urllib.request.Request(url, headers={"Accept": accept, "User-Agent": "build-update-site"})
    if token := os.environ.get("GITHUB_TOKEN"):
        # Not sent on to the storage server that GitHub redirects downloads to.
        request.add_unredirected_header("Authorization", f"Bearer {token}")
    with urllib.request.urlopen(request, timeout=60) as response:
        return response.read()


def list_releases(repository):
    """All published releases, the newest first, with their notes as HTML."""
    releases, page = [], 1
    while True:
        part = json.loads(get(f"{API}/repos/{repository}/releases?per_page=100&page={page}",
                              "application/vnd.github.html+json"))
        releases += part
        if len(part) < 100:
            break
        page += 1
    return sorted((r for r in releases if not r["draft"]), key=lambda r: r["published_at"], reverse=True)


def add_release(release, output):
    """Fetches the images of one release. Returns its entry for the list, or None if it has none."""
    images, version = [], None
    for asset in release["assets"]:
        match = IMAGE_NAME.fullmatch(asset["name"])
        if not match:
            continue
        model, version = match.groups()
        data = get(asset["url"], "application/octet-stream")
        file = f"firmware/{asset['name']}"
        os.makedirs(os.path.join(output, "firmware"), exist_ok=True)
        with open(os.path.join(output, file), "wb") as target:
            target.write(data)
        images.append({"model": model, "file": file, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()})
    if not images:
        return None
    return {"version": version, "date": release["published_at"][:10], "prerelease": release["prerelease"],
            "notes_html": release.get("body_html") or "", "images": images}


def main():
    parser = argparse.ArgumentParser(description="Builds the firmware update page")
    parser.add_argument("output")
    parser.add_argument("--repository", default="jfrede/Marconi2955")
    args = parser.parse_args()

    shutil.copytree(WEB, args.output, ignore=shutil.ignore_patterns("test", "package.json"))
    releases = [entry for r in list_releases(args.repository) if (entry := add_release(r, args.output))]
    with open(os.path.join(args.output, "firmware.json"), "w", encoding="utf-8") as target:
        json.dump({"releases": releases}, target, indent=1)
    print(f"{len(releases)} releases: {', '.join(r['version'] for r in releases) or 'none'}")


if __name__ == "__main__":
    main()
