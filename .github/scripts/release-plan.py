"""Print the commit and version for each pending release on main."""

import re
import subprocess
import sys


SEMVER = r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)"
RELEASE_TAG = re.compile(r"tag: refs/tags/v" + SEMVER)
COMMIT_HEADER = re.compile(r"([\w-]+)(?:\([^()\r\n]+\))?(!)?: \S")
CODE_BLOCK = re.compile(
    r"^ {0,3}(?P<fence>(?P<marker>`|~)(?P=marker){2,})(?!(?P=marker))[^\n]*\n"
    r".*?(?:^ {0,3}(?P=fence)(?P=marker)*[ \t]*$|\Z)",
    re.MULTILINE | re.DOTALL,
)
FOOTER_START = re.compile(r"\n[ \t]*\n(?=(?:[\w-]+|BREAKING CHANGE)(?:: | #)\S)")
BREAKING_CHANGE = re.compile(r"^BREAKING[ -]CHANGE: \S", re.MULTILINE)


def release_component(message):
    header = COMMIT_HEADER.match(message)
    if not header:
        return None
    if header[2]:
        return 0

    subject, _, body = message.partition("\n")
    message = subject + "\n" + CODE_BLOCK.sub("", body)
    footer = FOOTER_START.search(message)
    if footer and BREAKING_CHANGE.search(message, footer.end()):
        return 0
    return {"feat": 1, "fix": 2}.get(header[1].lower())


def release_plan(base_version):
    history = subprocess.check_output(
        [
            "git", "log", "--first-parent", "--decorate=full",
            "--decorate-refs=refs/tags/v*", "-z", "--format=%H%x00%D%x00%B",
        ],
        encoding="utf-8",
        errors="replace",
    )
    fields = history.removesuffix("\0").split("\0")
    pending = []
    reached_release = False
    for index in range(0, len(fields), 3):
        commit, decorations, message = fields[index:index + 3]
        versions = [
            tuple(map(int, tag.groups()))
            for ref in decorations.split(", ")
            if (tag := RELEASE_TAG.fullmatch(ref))
        ]
        if versions:
            base_version = max(base_version, *versions)
            reached_release = True
        if reached_release:
            continue
        component = release_component(message)
        if component is not None:
            pending.append((commit, component))

    version = list(base_version)
    for commit, component in reversed(pending):
        version[component] += 1
        version[component + 1:] = [0] * (2 - component)
        yield commit, ".".join(map(str, version))


if __name__ == "__main__":
    base = re.fullmatch(SEMVER, sys.argv[1])
    if not base:
        sys.exit("A versão inicial precisa usar MAJOR.MINOR.PATCH.")
    for commit, version in release_plan(tuple(map(int, base.groups()))):
        print(commit, version)
