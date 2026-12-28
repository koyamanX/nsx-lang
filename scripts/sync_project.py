#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Synchronize GitHub Issues, Pull Requests, Epics, and Project V2 ('NSX 1.0.0').

Capabilities:
1. Close Sync: Closes open issues referenced with Closing keywords ('Closes #N',
   'Fixes #N', 'Resolves #N') by PRs merged into 'develop' or 'master', ticks
   '- [x] #N' in open parent Epic task lists, and auto-closes completed Epics
   once all sub-issues are closed and no unchecked task items remain.
2. Membership Sync: Adds missing milestone ('v1.0.0') issues and issues linked to
   active PRs or feature/fix branches onto the Project V2 board.
3. Status Sync: Updates Project V2 'Status' ('Todo', 'In Progress', 'In Review',
   'Done') from live issue/PR/branch state and rolls child progress up to Epics.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass, field
import json
import os
import re
import subprocess
import sys
from typing import Any


CLOSING_KEYWORD_RE = re.compile(
    r"\b(?:close[sd]?|fix(?:e[sd])?|resolve[sd]?)\s*:?\s+#(\d+)\b",
    re.IGNORECASE,
)
ASSOC_ISSUE_BODY_RE = re.compile(
    r"(?:\b(?:close[sd]?|fix(?:e[sd])?|resolve[sd]?)\s*:?\s+|関連(?:Issue)?\s*:?\s*)#(\d+)\b",
    re.IGNORECASE,
)
BRANCH_ISSUE_RE = re.compile(
    r"^(?:refs/heads/)?(?:feature|fix|chore|docs|refactor|test)/(\d+)(?:-|$)"
)
TITLE_ISSUE_RE = re.compile(r"\(#(\d+)\)")
_TASK_MARKER_PREFIX = r"\s*(?:[-*+]|\d{1,9}[.)])\s+"
EPIC_TASK_ITEM_RE = re.compile(
    rf"^{_TASK_MARKER_PREFIX}\[([ xX])\]\s+#(\d+)\b", re.MULTILINE
)
UNCHECKED_TASK_ITEM_RE = re.compile(
    rf"^{_TASK_MARKER_PREFIX}\[ \]", re.MULTILINE
)
_FENCE_OPEN_TOKEN_RE = re.compile(r"^(`{3,}[^`]*|~{3,}.*)$")
_LIST_MARKER_AT_RE = re.compile(r"^([-*+]|\d{1,9}[.)])(?=[ \t]|$)")
_THEMATIC_BREAK_RE = re.compile(
    r"^(?:-[ \t]*){3,}$|^(?:\*[ \t]*){3,}$|^(?:_[ \t]*){3,}$"
)

REQUIRED_STATUSES = ("Todo", "In Progress", "In Review", "Done")
ACTIVE_BASE_BRANCHES = frozenset({"develop", "master"})
IN_PROGRESS_LABELS = frozenset({"in-progress", "in progress", "status: in-progress", "wip"})


@dataclass
class IssueRecord:
    number: int
    node_id: str
    state: str  # "open" | "closed"
    title: str
    body: str
    milestone: str | None
    labels: set[str] = field(default_factory=set)
    sub_issues: list[int] = field(default_factory=list)


@dataclass
class PullRequestRecord:
    number: int
    node_id: str
    state: str  # "open" | "closed"
    is_draft: bool
    merged: bool
    base_ref: str
    head_ref: str
    title: str
    body: str
    closing_issues: set[int] = field(default_factory=set)
    linked_issues: set[int] = field(default_factory=set)


@dataclass
class ProjectBoardItem:
    item_id: str
    content_type: str  # "Issue" | "PullRequest" | "DraftIssue"
    number: int | None
    content_node_id: str | None
    status: str | None


@dataclass
class ProjectMeta:
    project_id: str
    title: str
    status_field_id: str
    status_options: dict[str, str]
    items: list[ProjectBoardItem]


def run_gh(args: list[str], input_text: str | None = None) -> str:
    proc = subprocess.run(
        ["gh", *args],
        input=input_text,
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"gh {' '.join(args[:4])} failed (exit {proc.returncode}): {proc.stderr.strip()}"
        )
    return proc.stdout


def run_gh_graphql(query: str, variables: dict[str, Any]) -> dict[str, Any]:
    cmd = ["api", "graphql", "-f", f"query={query}"]
    for key, val in variables.items():
        if isinstance(val, int):
            cmd.extend(["-F", f"{key}={val}"])
        elif val is not None:
            cmd.extend(["-f", f"{key}={val}"])
    payload = json.loads(run_gh(cmd))
    if payload.get("errors"):
        raise RuntimeError(f"GraphQL errors: {json.dumps(payload['errors'])}")
    data = payload.get("data")
    if not isinstance(data, dict):
        raise RuntimeError("GraphQL response missing data object")
    return data


def run_gh_rest_paginated(endpoint: str) -> list[dict[str, Any]]:
    raw = run_gh(["api", "--paginate", endpoint])
    decoder = json.JSONDecoder()
    idx = 0
    length = len(raw)
    results: list[dict[str, Any]] = []
    while idx < length:
        while idx < length and raw[idx].isspace():
            idx += 1
        if idx >= length:
            break
        page, idx = decoder.raw_decode(raw, idx)
        if isinstance(page, list):
            for entry in page:
                if isinstance(entry, dict):
                    results.append(entry)
        elif isinstance(page, dict):
            results.append(page)
    return results


def _measure_indent(
    raw: str, start_idx: int = 0, start_col: int = 0
) -> tuple[int, int]:
    idx = start_idx
    col = start_col
    length = len(raw)
    while idx < length:
        ch = raw[idx]
        if ch == " ":
            col += 1
        elif ch == "\t":
            col += 4 - (col % 4)
        else:
            break
        idx += 1
    return idx, col


def _is_closing_fence_token(text: str, fence_char: str, min_len: int) -> bool:
    run = len(text) - len(text.lstrip(fence_char))
    return run >= min_len and text[run:].strip(" \t") == ""


def _update_list_containers(
    raw: str, idx: int, col: int, containers: list[list[int]]
) -> tuple[int, int, int]:
    while containers and col < containers[-1][0]:
        containers.pop()
    for entry in containers:
        entry[1] = 1
    base_col = containers[-1][0] if containers else 0
    while idx < len(raw) and col - base_col <= 3:
        tail = raw[idx:]
        if _THEMATIC_BREAK_RE.match(tail) is not None:
            break
        match = _LIST_MARKER_AT_RE.match(tail)
        if match is None:
            break
        marker_len = len(match.group(1))
        after_idx = idx + marker_len
        after_col = col + marker_len
        next_idx, next_col = _measure_indent(raw, after_idx, after_col)
        if next_idx == len(raw):
            base_col = after_col + 1
            containers.append([base_col, 0])
            return next_idx, base_col, base_col
        ws_cols = next_col - after_col
        base_col = after_col + (ws_cols if ws_cols <= 4 else 1)
        containers.append([base_col, 1])
        idx, col = next_idx, next_col
    return idx, col, base_col


@dataclass
class _FenceScanner:
    segments: list[tuple[bool, str]] = field(default_factory=list)
    buf: list[str] = field(default_factory=list)
    containers: list[list[int]] = field(default_factory=list)
    in_fence: bool = False
    fence_char: str = ""
    fence_len: int = 0
    fence_offset: int = 0

    def flush(self, is_fenced: bool) -> None:
        if self.buf:
            self.segments.append((is_fenced, "".join(self.buf)))
            self.buf = []

    def process_prose_line(self, line: str, raw: str) -> None:
        idx, col = _measure_indent(raw)
        if idx == len(raw):
            while self.containers and self.containers[-1][1] == 0:
                self.containers.pop()
            self.buf.append(line)
            return
        idx, col, base_col = _update_list_containers(
            raw, idx, col, self.containers
        )
        if idx < len(raw) and col - base_col <= 3:
            tail = raw[idx:]
            if _FENCE_OPEN_TOKEN_RE.match(tail) is not None:
                self.flush(False)
                self.fence_char = tail[0]
                self.fence_len = len(tail) - len(tail.lstrip(self.fence_char))
                self.fence_offset = base_col
                self.in_fence = True
        self.buf.append(line)

    def feed_line(self, line: str) -> None:
        raw = line.rstrip("\r\n")
        if not self.in_fence:
            self.process_prose_line(line, raw)
            return
        idx, col = _measure_indent(raw)
        if idx < len(raw) and col < self.fence_offset:
            self.flush(True)
            self.in_fence = False
            self.process_prose_line(line, raw)
            return
        self.buf.append(line)
        if (
            idx < len(raw)
            and col - self.fence_offset <= 3
            and _is_closing_fence_token(
                raw[idx:], self.fence_char, self.fence_len
            )
        ):
            self.flush(True)
            self.in_fence = False


def _split_markdown_fenced_blocks(markdown_text: str) -> list[tuple[bool, str]]:
    scanner = _FenceScanner()
    for line in markdown_text.splitlines(keepends=True):
        scanner.feed_line(line)
    scanner.flush(scanner.in_fence)
    return scanner.segments


def strip_fenced_code_blocks(markdown_text: str) -> str:
    return "".join(
        chunk
        for is_fenced, chunk in _split_markdown_fenced_blocks(markdown_text)
        if not is_fenced
    )


def _subn_outside_fenced_blocks(
    pattern: re.Pattern[str], repl: str, markdown_text: str
) -> tuple[str, int]:
    out: list[str] = []
    total = 0
    for is_fenced, chunk in _split_markdown_fenced_blocks(markdown_text):
        if is_fenced:
            out.append(chunk)
        else:
            updated, count = pattern.subn(repl, chunk)
            out.append(updated)
            total += count
    return "".join(out), total


def extract_pr_issue_links(
    head_ref: str, title: str, body: str
) -> tuple[set[int], set[int]]:
    clean_body = strip_fenced_code_blocks(body)
    closing = {int(m.group(1)) for m in CLOSING_KEYWORD_RE.finditer(clean_body)}
    linked = set(closing)
    branch_match = BRANCH_ISSUE_RE.match(head_ref)
    if branch_match is not None:
        linked.add(int(branch_match.group(1)))
    linked.update(int(m.group(1)) for m in TITLE_ISSUE_RE.finditer(title))
    if not linked:
        linked.update(int(m.group(1)) for m in ASSOC_ISSUE_BODY_RE.finditer(clean_body))
    return closing, linked


def fetch_repository_issues(repo: str) -> dict[int, IssueRecord]:
    raw_items = run_gh_rest_paginated(f"repos/{repo}/issues?state=all&per_page=100")
    issues: dict[int, IssueRecord] = {}
    for obj in raw_items:
        if "pull_request" in obj:
            continue
        num = int(obj["number"])
        body = obj.get("body") or ""
        ms_obj = obj.get("milestone")
        ms_title = ms_obj.get("title") if isinstance(ms_obj, dict) else None
        labels = {
            str(lbl.get("name", "")).strip().casefold()
            for lbl in (obj.get("labels") or [])
            if isinstance(lbl, dict) and lbl.get("name")
        }
        sub_nums: list[int] = []
        seen_subs: set[int] = set()
        for match in EPIC_TASK_ITEM_RE.finditer(strip_fenced_code_blocks(body)):
            child_num = int(match.group(2))
            if child_num != num and child_num not in seen_subs:
                seen_subs.add(child_num)
                sub_nums.append(child_num)
        issues[num] = IssueRecord(
            number=num,
            node_id=str(obj["node_id"]),
            state=str(obj["state"]).lower(),
            title=str(obj.get("title") or ""),
            body=body,
            milestone=ms_title,
            labels=labels,
            sub_issues=sub_nums,
        )
    return issues


def fetch_repository_prs(repo: str) -> dict[int, PullRequestRecord]:
    raw_prs = run_gh_rest_paginated(f"repos/{repo}/pulls?state=all&per_page=100")
    prs: dict[int, PullRequestRecord] = {}
    for obj in raw_prs:
        num = int(obj["number"])
        head_ref = str((obj.get("head") or {}).get("ref") or "")
        base_ref = str((obj.get("base") or {}).get("ref") or "")
        title = str(obj.get("title") or "")
        body = str(obj.get("body") or "")
        closing, linked = extract_pr_issue_links(head_ref, title, body)
        prs[num] = PullRequestRecord(
            number=num,
            node_id=str(obj["node_id"]),
            state=str(obj["state"]).lower(),
            is_draft=bool(obj.get("draft", False)),
            merged=obj.get("merged_at") is not None,
            base_ref=base_ref,
            head_ref=head_ref,
            title=title,
            body=body,
            closing_issues=closing,
            linked_issues=linked,
        )
    return prs


def fetch_active_branch_issues(repo: str) -> set[int]:
    refs = run_gh_rest_paginated(f"repos/{repo}/git/matching-refs/heads/")
    active: set[int] = set()
    for ref_obj in refs:
        ref_name = str(ref_obj.get("ref") or "")
        m = BRANCH_ISSUE_RE.match(ref_name)
        if m is not None:
            active.add(int(m.group(1)))
    return active


_PROJECT_META_QUERY_TMPL = """
query($owner: String!, $number: Int!) {{
  {owner_kind}(login: $owner) {{
    projectV2(number: $number) {{
      id
      title
      fields(first: 50) {{
        nodes {{
          ... on ProjectV2SingleSelectField {{
            id
            name
            options {{
              id
              name
            }}
          }}
        }}
      }}
    }}
  }}
}}
"""

_PROJECT_ITEMS_QUERY_TMPL = """
query($owner: String!, $number: Int!, $cursor: String) {{
  {owner_kind}(login: $owner) {{
    projectV2(number: $number) {{
      items(first: 100, after: $cursor) {{
        pageInfo {{
          hasNextPage
          endCursor
        }}
        nodes {{
          id
          fieldValueByName(name: "Status") {{
            ... on ProjectV2ItemFieldSingleSelectValue {{
              name
            }}
          }}
          content {{
            __typename
            ... on Issue {{
              id
              number
            }}
            ... on PullRequest {{
              id
              number
            }}
          }}
        }}
      }}
    }}
  }}
}}
"""


def _resolve_project_owner_kind(owner: str, number: int) -> tuple[str, dict[str, Any]]:
    last_err: Exception | None = None
    for kind in ("user", "organization"):
        try:
            data = run_gh_graphql(
                _PROJECT_META_QUERY_TMPL.format(owner_kind=kind),
                {"owner": owner, "number": number},
            )
            holder = data.get(kind)
            proj = holder.get("projectV2") if isinstance(holder, dict) else None
            if isinstance(proj, dict) and proj.get("id"):
                return kind, proj
        except RuntimeError as err:
            last_err = err
    raise RuntimeError(
        f"Could not locate ProjectV2 #{number} under '{owner}'"
        + (f": {last_err}" if last_err else "")
    )


def _extract_status_field(proj: dict[str, Any]) -> tuple[str, dict[str, str]]:
    for f_node in (proj.get("fields") or {}).get("nodes") or []:
        if not isinstance(f_node, dict) or f_node.get("name") != "Status":
            continue
        field_id = str(f_node.get("id") or "")
        options = {
            str(opt["name"]): str(opt["id"])
            for opt in (f_node.get("options") or [])
            if isinstance(opt, dict) and opt.get("name") and opt.get("id")
        }
        return field_id, options
    return "", {}


def _parse_project_item_node(node: dict[str, Any]) -> ProjectBoardItem:
    content = node.get("content") or {}
    fv = node.get("fieldValueByName") or {}
    cur_status = str(fv["name"]) if isinstance(fv, dict) and fv.get("name") else None
    return ProjectBoardItem(
        item_id=str(node["id"]),
        content_type=str(content.get("__typename") or "DraftIssue"),
        number=int(content["number"]) if "number" in content else None,
        content_node_id=str(content["id"]) if "id" in content else None,
        status=cur_status,
    )


def fetch_project_board(owner: str, number: int) -> ProjectMeta:
    owner_kind, proj = _resolve_project_owner_kind(owner, number)
    project_id = str(proj["id"])
    title = str(proj.get("title") or "")
    status_field_id, status_options = _extract_status_field(proj)

    missing_opts = [name for name in REQUIRED_STATUSES if name not in status_options]
    if not status_field_id or missing_opts:
        raise RuntimeError(
            f"Project '{title}' (#{number}) is missing required Status options: {missing_opts}"
        )

    items: list[ProjectBoardItem] = []
    cursor: str | None = None
    items_query = _PROJECT_ITEMS_QUERY_TMPL.format(owner_kind=owner_kind)
    while True:
        data = run_gh_graphql(
            items_query, {"owner": owner, "number": number, "cursor": cursor}
        )
        conn = data[owner_kind]["projectV2"]["items"]
        items.extend(
            _parse_project_item_node(n)
            for n in (conn.get("nodes") or [])
            if isinstance(n, dict)
        )
        page_info = conn.get("pageInfo") or {}
        if not page_info.get("hasNextPage"):
            break
        cursor = str(page_info["endCursor"])

    return ProjectMeta(
        project_id=project_id,
        title=title,
        status_field_id=status_field_id,
        status_options=status_options,
        items=items,
    )


def _close_merged_pr_issues(
    repo: str,
    issues: dict[int, IssueRecord],
    prs: dict[int, PullRequestRecord],
    dry_run: bool,
) -> int:
    merged_closing_prs: dict[int, list[int]] = {}
    for pr in sorted(prs.values(), key=lambda p: p.number):
        if not pr.merged or pr.base_ref not in ACTIVE_BASE_BRANCHES:
            continue
        for iss_num in sorted(pr.closing_issues):
            merged_closing_prs.setdefault(iss_num, []).append(pr.number)

    closed_count = 0
    for iss_num, pr_nums in sorted(merged_closing_prs.items()):
        iss = issues.get(iss_num)
        if iss is None or iss.state == "closed":
            continue
        pr_list_str = ", ".join(f"#{n}" for n in pr_nums)
        print(f"[close-sync] Closing issue #{iss_num} (merged via PR {pr_list_str})")
        if not dry_run:
            run_gh(
                [
                    "api",
                    "-X",
                    "PATCH",
                    f"repos/{repo}/issues/{iss_num}",
                    "-f",
                    "state=closed",
                    "-f",
                    "state_reason=completed",
                ]
            )
        iss.state = "closed"
        closed_count += 1
    return closed_count


def _tick_closed_epic_children(
    repo: str,
    epic: IssueRecord,
    issues: dict[int, IssueRecord],
    dry_run: bool,
) -> bool:
    new_body = epic.body
    ticked_children: list[int] = []
    for child_num in epic.sub_issues:
        child = issues.get(child_num)
        if child is None or child.state != "closed":
            continue
        item_re = re.compile(
            rf"^({_TASK_MARKER_PREFIX})\[ \](\s+#{child_num}\b)", re.MULTILINE
        )
        updated, n_subs = _subn_outside_fenced_blocks(item_re, r"\1[x]\2", new_body)
        if n_subs > 0:
            new_body = updated
            ticked_children.append(child_num)

    if not ticked_children or new_body == epic.body:
        return False

    kids = ", ".join(f"#{n}" for n in ticked_children)
    print(f"[epic-sync] Checking off {kids} in Epic #{epic.number}")
    if not dry_run:
        run_gh(
            [
                "api",
                "-X",
                "PATCH",
                f"repos/{repo}/issues/{epic.number}",
                "--input",
                "-",
            ],
            input_text=json.dumps({"body": new_body}),
        )
    epic.body = new_body
    return True


def _is_epic_completed(epic: IssueRecord, issues: dict[int, IssueRecord]) -> bool:
    if not epic.sub_issues:
        return False
    all_children_closed = all(
        child_num in issues and issues[child_num].state == "closed"
        for child_num in epic.sub_issues
    )
    if not all_children_closed:
        return False
    return UNCHECKED_TASK_ITEM_RE.search(strip_fenced_code_blocks(epic.body)) is None


def sync_merged_pr_closures_and_epic_checklists(
    repo: str,
    issues: dict[int, IssueRecord],
    prs: dict[int, PullRequestRecord],
    dry_run: bool,
) -> tuple[int, int]:
    closed_count = _close_merged_pr_issues(repo, issues, prs, dry_run)
    updated_epics: set[int] = set()

    progressed = True
    while progressed:
        progressed = False
        for epic in sorted(issues.values(), key=lambda i: i.number):
            if epic.state != "open" or not epic.sub_issues:
                continue
            if _tick_closed_epic_children(repo, epic, issues, dry_run):
                updated_epics.add(epic.number)
                progressed = True
            if _is_epic_completed(epic, issues):
                print(
                    f"[epic-sync] Closing completed Epic #{epic.number} "
                    "(all sub-issues closed)"
                )
                if not dry_run:
                    run_gh(
                        [
                            "api",
                            "-X",
                            "PATCH",
                            f"repos/{repo}/issues/{epic.number}",
                            "-f",
                            "state=closed",
                            "-f",
                            "state_reason=completed",
                        ]
                    )
                epic.state = "closed"
                closed_count += 1
                progressed = True

    return closed_count, len(updated_epics)


def add_item_to_project(project_id: str, content_node_id: str) -> str:
    mutation = """
    mutation($projectId: ID!, $contentId: ID!) {
      addProjectV2ItemById(input: {projectId: $projectId, contentId: $contentId}) {
        item {
          id
        }
      }
    }
    """
    data = run_gh_graphql(
        mutation, {"projectId": project_id, "contentId": content_node_id}
    )
    return str(data["addProjectV2ItemById"]["item"]["id"])


def update_project_item_status(
    project_id: str, item_id: str, field_id: str, option_id: str
) -> None:
    mutation = """
    mutation($projectId: ID!, $itemId: ID!, $fieldId: ID!, $optionId: String!) {
      updateProjectV2ItemFieldValue(
        input: {
          projectId: $projectId
          itemId: $itemId
          fieldId: $fieldId
          value: { singleSelectOptionId: $optionId }
        }
      ) {
        projectV2Item {
          id
        }
      }
    }
    """
    run_gh_graphql(
        mutation,
        {
            "projectId": project_id,
            "itemId": item_id,
            "fieldId": field_id,
            "optionId": option_id,
        },
    )


def _should_enroll_issue(
    iss: IssueRecord,
    milestone_title: str,
    open_pr_linked_issues: set[int],
    active_branch_issues: set[int],
) -> bool:
    if milestone_title and iss.milestone == milestone_title:
        return True
    if iss.number in open_pr_linked_issues:
        return True
    return iss.state == "open" and iss.number in active_branch_issues


def ensure_board_membership(
    board: ProjectMeta,
    issues: dict[int, IssueRecord],
    prs: dict[int, PullRequestRecord],
    active_branch_issues: set[int],
    milestone_title: str,
    dry_run: bool,
) -> int:
    on_board_issues = {
        it.number for it in board.items if it.content_type == "Issue" and it.number is not None
    }
    open_pr_linked_issues: set[int] = set()
    for pr in prs.values():
        if pr.state == "open" and pr.base_ref in ACTIVE_BASE_BRANCHES:
            open_pr_linked_issues.update(pr.linked_issues)

    candidates = [
        iss
        for iss in sorted(issues.values(), key=lambda i: i.number)
        if iss.number not in on_board_issues
        and _should_enroll_issue(
            iss, milestone_title, open_pr_linked_issues, active_branch_issues
        )
    ]

    added = 0
    for iss in candidates:
        print(f"[board-add] Adding issue #{iss.number} ('{iss.title[:55]}') to '{board.title}'")
        item_id = (
            f"DRY_RUN_ITEM_{iss.number}"
            if dry_run
            else add_item_to_project(board.project_id, iss.node_id)
        )
        board.items.append(
            ProjectBoardItem(
                item_id=item_id,
                content_type="Issue",
                number=iss.number,
                content_node_id=iss.node_id,
                status=None,
            )
        )
        added += 1
    return added


def _index_open_prs_by_issue(
    issues: dict[int, IssueRecord], prs: dict[int, PullRequestRecord]
) -> tuple[dict[int, list[int]], dict[int, list[int]]]:
    ready_by_issue: dict[int, list[int]] = {}
    draft_by_issue: dict[int, list[int]] = {}
    for pr in prs.values():
        if pr.state != "open" or pr.base_ref not in ACTIVE_BASE_BRANCHES:
            continue
        target_map = draft_by_issue if pr.is_draft else ready_by_issue
        for iss_num in pr.linked_issues:
            iss_obj = issues.get(iss_num)
            if iss_obj is not None and iss_obj.sub_issues and iss_num not in pr.closing_issues:
                continue
            target_map.setdefault(iss_num, []).append(pr.number)
    return ready_by_issue, draft_by_issue


def _rollup_open_epic_progress(
    issues: dict[int, IssueRecord], desired: dict[int, str]
) -> None:
    active_child_states = ("In Progress", "In Review", "Done")
    changed = True
    while changed:
        changed = False
        for num, iss in issues.items():
            if iss.state != "open" or not iss.sub_issues or desired[num] != "Todo":
                continue
            has_started_child = any(
                desired.get(c, "Todo") in active_child_states
                for c in iss.sub_issues
                if c in issues
            )
            if has_started_child:
                desired[num] = "In Progress"
                changed = True


def compute_desired_issue_statuses(
    issues: dict[int, IssueRecord],
    prs: dict[int, PullRequestRecord],
    active_branch_issues: set[int],
) -> dict[int, str]:
    open_ready, open_draft = _index_open_prs_by_issue(issues, prs)
    desired: dict[int, str] = {}
    for num, iss in issues.items():
        if iss.state == "closed":
            desired[num] = "Done"
        elif num in open_ready:
            desired[num] = "In Review"
        elif (
            num in open_draft
            or num in active_branch_issues
            or bool(iss.labels & IN_PROGRESS_LABELS)
        ):
            desired[num] = "In Progress"
        else:
            desired[num] = "Todo"
    _rollup_open_epic_progress(issues, desired)
    return desired


def compute_desired_pr_status(pr: PullRequestRecord) -> str | None:
    if pr.merged:
        return "Done"
    if pr.state == "open":
        return "In Progress" if pr.is_draft else "In Review"
    return None


def sync_board_statuses(
    board: ProjectMeta,
    issues: dict[int, IssueRecord],
    prs: dict[int, PullRequestRecord],
    desired_issue_status: dict[int, str],
    dry_run: bool,
) -> int:
    updated = 0
    for item in board.items:
        target_status: str | None = None
        label = item.item_id
        if item.content_type == "Issue" and item.number is not None:
            if item.number not in issues:
                continue
            target_status = desired_issue_status.get(item.number)
            label = f"Issue #{item.number}"
        elif item.content_type == "PullRequest" and item.number is not None:
            pr = prs.get(item.number)
            if pr is None:
                continue
            target_status = compute_desired_pr_status(pr)
            label = f"PR #{item.number}"

        if target_status is None or item.status == target_status:
            continue

        opt_id = board.status_options[target_status]
        print(f"[status-sync] {label}: {item.status!r} -> {target_status!r}")
        if not dry_run:
            update_project_item_status(
                board.project_id,
                item.item_id,
                board.status_field_id,
                opt_id,
            )
        item.status = target_status
        updated += 1
    return updated


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    default_repo = os.environ.get("GITHUB_REPOSITORY", "koyamanX/nsx-lang")
    default_owner = default_repo.split("/", 1)[0]
    default_proj_num = int(os.environ.get("NSX_PROJECT_NUMBER", "11"))

    parser = argparse.ArgumentParser(
        description="Synchronize NSX 1.0.0 GitHub Project V2 board and issue states."
    )
    parser.add_argument(
        "--repo",
        default=default_repo,
        help="Target GitHub repository in OWNER/REPO format (default: %(default)s)",
    )
    parser.add_argument(
        "--project-owner",
        default=default_owner,
        help="GitHub user or org owning the Project V2 board (default: %(default)s)",
    )
    parser.add_argument(
        "--project-number",
        type=int,
        default=default_proj_num,
        help="Project V2 number (default: %(default)s)",
    )
    parser.add_argument(
        "--milestone",
        default="v1.0.0",
        help="Milestone title auto-enrolled onto the Project board (default: %(default)s)",
    )
    parser.add_argument(
        "--skip-project-board",
        action="store_true",
        help="Run merged-PR issue closures and Epic checklist updates only.",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="Print planned mutations without modifying GitHub issues or Project items.",
    )
    parser.add_argument(
        "--self-test",
        action="store_true",
        help="Run built-in Markdown list-container fence and Epic checklist regression tests.",
    )
    return parser.parse_args(argv)


def _assert_list_container_fence_cases() -> None:
    c2 = IssueRecord(2, "N2", "closed", "Child 2", "", "v1.0.0")

    # Form 1: inline list-item fence opener (`- ```text`) with indented closer
    body_inline = (
        "- [ ] #2\n"
        "- ```text\n"
        "  - [ ] #2\n"
        "  ```\n"
        "- [ ] Finish verification\n"
    )
    e_inline = IssueRecord(1, "N1", "open", "E1", body_inline, "v1.0.0", sub_issues=[2])
    assert _tick_closed_epic_children("o/r", e_inline, {1: e_inline, 2: c2}, True)
    assert "  - [ ] #2\n" in e_inline.body
    assert not _is_epic_completed(e_inline, {1: e_inline, 2: c2})

    # Form 2: fence indented 4 spaces beneath `- Example:`
    body_indented = (
        "- [ ] #2\n"
        "- Example:\n"
        "    ```markdown\n"
        "    - [ ] #2\n"
        "    ```\n"
    )
    e_ind = IssueRecord(3, "N3", "open", "E3", body_indented, "v1.0.0", sub_issues=[2])
    assert _tick_closed_epic_children("o/r", e_ind, {3: e_ind, 2: c2}, True)
    assert e_ind.body.startswith("- [x] #2\n")
    assert "    - [ ] #2\n" in e_ind.body
    assert _is_epic_completed(e_ind, {3: e_ind, 2: c2})

    # Form 3: unclosed fence indented beneath `- Example:` ended by sibling item
    body_unclosed = (
        "- [x] #2\n"
        "- Example:\n"
        "  ```\n"
        "  - [ ] #2\n"
        "- [ ] Finish verification\n"
    )
    e_unc = IssueRecord(4, "N4", "open", "E4", body_unclosed, "v1.0.0", sub_issues=[2])
    assert not _tick_closed_epic_children("o/r", e_unc, {4: e_unc, 2: c2}, True)
    assert "  - [ ] #2\n" in e_unc.body
    assert not _is_epic_completed(e_unc, {4: e_unc, 2: c2})


def run_self_tests() -> None:
    _assert_list_container_fence_cases()

    c2 = IssueRecord(2, "N2", "closed", "Child 2", "", "v1.0.0")
    for marker in ("* [ ] Finish", "+ [ ] Docs", "1. [ ] Step", "2) [ ] Step"):
        ep = IssueRecord(5, "N5", "open", "E5", f"- [x] #2\n{marker}\n", "v1.0.0", sub_issues=[2])
        assert not _is_epic_completed(ep, {5: ep, 2: c2})

    parent = IssueRecord(10, "N10", "open", "P", "- [ ] #11\n- [ ] #20\n", "v1.0.0", sub_issues=[11, 20])
    leaf11 = IssueRecord(11, "N11", "closed", "L11", "", "v1.0.0")
    sub20 = IssueRecord(20, "N20", "open", "S20", "* [ ] #21\n", "v1.0.0", sub_issues=[21])
    leaf21 = IssueRecord(21, "N21", "closed", "L21", "", "v1.0.0")
    closed_cnt, updated_cnt = sync_merged_pr_closures_and_epic_checklists(
        "o/r", {10: parent, 11: leaf11, 20: sub20, 21: leaf21}, {}, True
    )
    assert (closed_cnt, updated_cnt) == (2, 2)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    if args.self_test:
        run_self_tests()
        print("[project-sync] self-tests OK")
        return 0
    issues = fetch_repository_issues(args.repo)
    prs = fetch_repository_prs(args.repo)

    closed_issues, updated_epics = sync_merged_pr_closures_and_epic_checklists(
        args.repo, issues, prs, args.dry_run
    )
    mode = "dry-run" if args.dry_run else "applied"
    if args.skip_project_board:
        print(
            f"[project-sync] ({mode}, issues-only) "
            f"closed_issues={closed_issues}, updated_epics={updated_epics}"
        )
        return 0

    active_branch_issues = fetch_active_branch_issues(args.repo)
    board = fetch_project_board(args.project_owner, args.project_number)
    added_items = ensure_board_membership(
        board,
        issues,
        prs,
        active_branch_issues,
        args.milestone,
        args.dry_run,
    )
    desired_statuses = compute_desired_issue_statuses(
        issues, prs, active_branch_issues
    )
    updated_statuses = sync_board_statuses(
        board, issues, prs, desired_statuses, args.dry_run
    )

    print(
        f"[project-sync] ({mode}) project='{board.title}' (#{args.project_number}): "
        f"closed_issues={closed_issues}, updated_epics={updated_epics}, "
        f"added_items={added_items}, updated_statuses={updated_statuses}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
