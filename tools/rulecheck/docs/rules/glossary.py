"""术语表覆盖检查：docs/glossary.md 必须覆盖核心缩写。"""

from __future__ import annotations

import re
from pathlib import Path

from rulecheck.registry import Finding, Rule

TERMS = ("L2P", "PBA", "PAA", "META", "SB", "BBT", "GC", "WL", "CP", "VWC")
GLOSSARY_REL = Path("docs/glossary.md")


def _check_glossary(root: Path) -> list[Finding]:
    path = root / GLOSSARY_REL
    if not path.is_file():
        return [
            Finding(
                path=path,
                line=1,
                message="缺少 docs/glossary.md",
                severity="warning",
                category="glossary",
            )
        ]

    text = path.read_text(encoding="utf-8", errors="ignore")
    findings: list[Finding] = []
    for term in TERMS:
        if not re.search(rf"\b{re.escape(term)}\b", text):
            findings.append(
                Finding(
                    path=path,
                    line=1,
                    message=f"术语表缺少 `{term}`",
                    severity="warning",
                    category="glossary",
                )
            )
    return findings


def check(root: Path, targets: list[Path] | None) -> list[Finding]:
    # 术语表只有一处；targets 只用于避免在单文件检查时重复报。
    if targets is not None and not any(
        path.resolve() == (root / GLOSSARY_REL).resolve() for path in targets
    ):
        return []
    return _check_glossary(root)


def selftest() -> tuple[bool, str]:
    import tempfile

    failures: list[str] = []
    with tempfile.TemporaryDirectory() as td:
        root = Path(td)
        path = root / GLOSSARY_REL
        path.parent.mkdir(parents=True)
        path.write_text("\n".join(TERMS) + "\n", encoding="utf-8")
        if check(root, None):
            failures.append("complete glossary flagged")
        path.write_text("L2P PBA PAA META SB BBT GC WL CP\n", encoding="utf-8")
        if not any("VWC" in item.message for item in check(root, None)):
            failures.append("missing glossary term not caught")
    return (not failures, "; ".join(failures))


RULE = Rule(
    rule_id="DOC-GLOSSARY",
    title="术语表核心缩写覆盖",
    kind="doc",
    check=check,
    selftest=selftest,
    roots=("docs",),
    suffixes=(".md",),
)
