"""术语首现格式与禁用机翻词检查。

首现格式：`专业中文（English）`（warning）。
禁用词：机翻/OCR 常见污染，直接 error。
术语表本身在 docs/glossary.md，由 glossary.py 检查覆盖。
"""

from __future__ import annotations

import re
from pathlib import Path

from rulecheck.docs import policy
from rulecheck.docs.model import parse_document
from rulecheck.docs.rules.layering import collect_docs
from rulecheck.registry import Finding, Rule

TERMS = {
    "garbage collection": "垃圾回收",
    "wear leveling": "磨损均衡",
    "write amplification": "写放大",
    "write-back": "写回",
    "program-before-map": "先编程后映射",
    "deferred write completion": "待入账",
    "logical-to-physical": "逻辑到物理映射",
    "read disturb": "读干扰",
    "predictive failure analysis": "预测性失效分析",
    "volatile write cache": "易失写缓存",
    "read recovery": "读恢复",
    "over-provisioning": "预留空间",
    "super block": "超级块",
    "die": "裸片",
    "flush": "缓存同步",
    "backend": "后端",
    "plane": "平面",
    "block": "块",
    "page": "页",
    "channel": "通道",
    "host request": "主机请求",
    "host entry": "主机请求表项",
    "host mutex": "主机互斥锁",
    "group status": "组状态",
    "completion status": "完成状态",
    "complete flag": "完成标志",
    "session generation": "会话代次",
    "descriptor": "描述符",
    "doorbell": "门铃",
}

FORBIDDEN = {
    "模具": "die（裸片）",
    "冲洗": "flush（缓存同步）",
    "冲洗复位": "FLUSH 撤销",
    "颈部": "backend（后端）",
}

INLINE_CODE_RX = re.compile(r"`[^`]*`")


def _first_use_is_bilingual(line: str, english: str, chinese: str) -> bool:
    """同一行是否出现 `中文（English...）`（允许缩写/说明夹在括号内）。"""
    pattern = re.compile(
        rf"{re.escape(chinese)}[^。；\n]{{0,20}}[（(][^）)]*{re.escape(english)}[^）)]*[）)]",
        re.IGNORECASE,
    )
    return pattern.search(line) is not None


def _check_file(root: Path, path: Path) -> list[Finding]:
    try:
        rel = str(path.relative_to(root))
    except ValueError:
        rel = str(path)

    findings: list[Finding] = []
    seen: set[str] = set()
    is_design = policy.category_of(rel) == "design"
    is_glossary = rel == "docs/glossary.md"

    for doc_line in parse_document(path.read_text(encoding="utf-8", errors="ignore")):
        if doc_line.skip:
            continue

        if not is_glossary:
            for bad, good in FORBIDDEN.items():
                if bad in doc_line.text:
                    findings.append(
                        Finding(
                            path=path,
                            line=doc_line.number,
                            message=f"禁用机翻词 `{bad}`；应为 `{good}`",
                            severity="error",
                            category="terms",
                        )
                    )

        if not is_design:
            continue
        if doc_line.text.lstrip().startswith(("# ", "## ", "### ", "- [")):
            continue

        text = INLINE_CODE_RX.sub("", doc_line.text)
        for english, chinese in TERMS.items():
            if english in seen:
                continue
            if not re.search(rf"\b{re.escape(english)}\b", text, re.IGNORECASE):
                continue
            seen.add(english)
            if not _first_use_is_bilingual(text, english, chinese):
                findings.append(
                    Finding(
                        path=path,
                        line=doc_line.number,
                        message=f"术语 `{english}` 首现应写 `{chinese}（{english}）`",
                        severity="warning",
                        category="terms",
                    )
                )
    return findings


def check(root: Path, targets: list[Path] | None) -> list[Finding]:
    paths = targets if targets is not None else collect_docs(root)
    findings: list[Finding] = []
    for path in paths:
        findings.extend(_check_file(root, path))
    return findings


def selftest() -> tuple[bool, str]:
    import tempfile

    failures: list[str] = []
    with tempfile.TemporaryDirectory() as td:
        root = Path(td)
        design = root / "docs/design/ftl_design.md"
        design.parent.mkdir(parents=True)
        design.write_text("垃圾回收（garbage collection）是核心。\n", encoding="utf-8")
        if check(root, None):
            failures.append("bilingual first use flagged")
        design.write_text("garbage collection 是核心。\n", encoding="utf-8")
        if not any("首现应写" in item.message for item in check(root, None)):
            failures.append("missing bilingual form not caught")
        design.write_text("模具是常见机翻。\n", encoding="utf-8")
        if not any("禁用机翻词" in item.message for item in check(root, None)):
            failures.append("forbidden term not caught")
    return (not failures, "; ".join(failures))


RULE = Rule(
    rule_id="DOC-TERM",
    title="术语首现格式与禁用机翻词",
    kind="doc",
    check=check,
    selftest=selftest,
    roots=("docs",),
    suffixes=(".md",),
)
