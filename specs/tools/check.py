#!/usr/bin/env python3
"""Run NSL source cases against one JSON-lines adapter process per case."""
import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field
import hashlib
import json
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


class CaseError(ValueError):
    pass


# Only a whole-line comment can be an instruction. Treat uppercase tags
# as reserved so that a misspelt assertion cannot silently become a pass.
DIRECTIVE = re.compile(r"[ \t]*//[ \t]*([A-Z][A-Z0-9_-]*):[ \t]*(.*)")
TAG = re.compile(r"[ \t]*//[ \t]*([A-Z][A-Z0-9_-]*)\b")
METADATA = {"SPEC", "EXPECT", "TOP", "RESET", "RESET-MODE", "TARGET", "EDITION",
            "CLOCK-NAME", "RESET-NAME", "CLOCK-PERIOD-NS", "FIRST-EDGE-NS"}
EVENTS = {"TICK", "RESET-ON", "RESET-OFF", "DRIVE", "SAMPLE"}
DIAGNOSTIC_MODES = {"DIAG", "DIAG-SET", "DIAG-SUBSET"}
KEYWORDS = METADATA | EVENTS | DIAGNOSTIC_MODES | {"CHECK", "CHECK-PORTS", "CHECK-EVENTS", "CHECK-DETAIL",
                               "NO-DIAGNOSTIC-AT", "MEMORY-FILE", "EXTRA-SOURCE"}
SPEC_ID = re.compile(r"(?:NSX-(?:[0-9]+|[A-Z])(?:\.[0-9]+)+|EBNF)-[0-9]{3}")
NAME = re.compile(r"[A-Za-z][A-Za-z0-9_]*")
DIAGNOSTIC = re.compile(r"[A-Z][A-Z0-9_]*")
DECIMAL = re.compile(r"-?[0-9]+")
MSB = re.compile(r"msb\(([0-9]+)\)")


@dataclass
class Case:
    path: Path
    source: str = ""
    metadata: dict = field(default_factory=dict)
    status_line: int = 1
    diagnostics: list = field(default_factory=list)
    diagnostic_mode: str = ""
    observations: dict = field(default_factory=dict)
    observation_lines: dict = field(default_factory=dict)
    memory_files: dict = field(default_factory=dict)
    extra_sources: dict = field(default_factory=dict)
    no_diagnostic_at: list = field(default_factory=list)
    diagnostic_line: int = 1
    actions: list = field(default_factory=list)
    checks: list = field(default_factory=list)

    def request(self):
        # インクルード検索のため試験ファイルのディレクトリをアダプターへ渡す。
        request = {"source": self.source, "source_name": self.path.name,
                "source_dir": str(self.path.resolve().parent),
                "top": self.metadata.get("TOP"), "reset": self.metadata.get("RESET", "positive"),
                "actions": self.actions}
        config = {key.lower().replace("-", "_"): self.metadata[key]
                  for key in ("CLOCK-NAME", "RESET-NAME", "RESET-MODE", "TARGET", "EDITION", "CLOCK-PERIOD-NS", "FIRST-EDGE-NS") if key in self.metadata}
        if config:
            request["config"] = config
        observe = set(self.observations)
        if self.no_diagnostic_at:
            observe.add("details")
        if observe:
            request["observe"] = sorted(observe)
        files = dict(self.memory_files)
        for fname, extra_lines in self.extra_sources.items():
            files[fname] = "\n".join(extra_lines) + "\n"
        if files:
            request["files"] = files
        if self.extra_sources:
            request["extra_sources"] = list(self.extra_sources.keys())
        return request


def validate_observation(key, value, *, expectation=False):
    if key == "ports":
        if not isinstance(value, dict):
            raise ValueError("ports must be an object")
        for name, port in value.items():
            if (not NAME.fullmatch(name) or not isinstance(port, list) or len(port) != 2
                    or port[0] not in ("input", "output", "inout")
                    or type(port[1]) is not int or port[1] <= 0):
                raise ValueError(f"invalid port definition for {name!r}")
    elif key == "events":
        if not isinstance(value, list):
            raise ValueError("events must be an array")
        allowed = {"tick", "kind", "text", "time_ns"}
        if expectation:
            allowed.add("min_count")
        for event in value:
            if (not isinstance(event, dict) or not {"tick", "kind", "text"} <= set(event)
                    or set(event) - allowed
                    or type(event["tick"]) is not int or event["tick"] < 0
                    or ("time_ns" in event and (type(event["time_ns"]) is not int or event["time_ns"] < 0))
                    or ("min_count" in event and (type(event["min_count"]) is not int or event["min_count"] < 1))
                    or event["kind"] not in ("display", "write", "monitor", "finish", "stop", "hazard", "error-stop")
                    or not isinstance(event["text"], str)):
                raise ValueError(f"invalid NSL event {event!r}")
        if expectation and len({"time_ns" in event for event in value}) > 1:
            raise ValueError("set time_ns on every expected event or omit it throughout the case")
    elif key == "details":
        if not isinstance(value, list):
            raise ValueError("diagnostic details must be an array")
        for item in value:
            required = set() if expectation else {"file", "line", "column", "reason"}
            allowed = {"file", "line", "column", "reason", "stage", "code"}
            if expectation:
                allowed.update({"mentions", "has_reason"})
            if not isinstance(item, dict) or not item or not required <= item.keys() <= allowed:
                raise ValueError("invalid diagnostic detail fields")
            for field, entry in item.items():
                if field in ("line", "column"):
                    ok = type(entry) is int and entry > 0
                elif field == "has_reason":
                    ok = entry is True
                else:
                    ok = isinstance(entry, str) and bool(entry.strip())
                if not ok:
                    raise ValueError(f"invalid diagnostic detail {field}")
    return value


def parse_value(token, expected):
    if DECIMAL.fullmatch(token):
        number = int(token)
        if expected or number >= 0:
            return number
    if token == "z" or (expected and token in ("x", "*")):
        return token
    msb = MSB.fullmatch(token)
    if expected and msb:
        return ("msb", int(msb[1]))
    raise ValueError(f"invalid {'CHECK' if expected else 'DRIVE'} value {token!r}")


def signal_values(text, expected):
    signals = {}
    for binding in text.split():
        name, equals, token = binding.partition("=")
        if not equals or not NAME.fullmatch(name):
            raise ValueError(f"invalid signal binding {binding!r}")
        if name in signals:
            raise ValueError(f"duplicate signal {name!r}")
        signals[name] = parse_value(token, expected)
    if not signals:
        raise ValueError("expected one or more signal bindings")
    return signals


def block_comment_after(line, inside):
    """Track comment boundaries without interpreting the program under test."""
    index = 0
    while index < len(line):
        if inside:
            index = line.find("*/", index)
            if index < 0:
                return True
            index += 2
            inside = False
        elif line.startswith("//", index):
            break
        elif line.startswith("/*", index):
            inside = True
            index += 2
        elif line[index] == '"':
            index += 1
            while index < len(line):
                char = line[index]
                index += 1
                if char == '"':
                    break
                if char == "\\":
                    index += 1
        else:
            index += 1
    return inside


def read_case(path):
    # Reading bytes preserves CRLF, BOM, blank lines and the final newline.
    data = path.read_bytes()
    try:
        source = data.decode("utf-8")
    except UnicodeDecodeError as exc:
        line = len(re.findall(br"\r\n|\r|\n", data[:exc.start])) + 1
        raise CaseError(f"{path}:{line}: input is not UTF-8") from exc

    case = Case(path)
    source_lines = []
    pending = None
    first_event = None
    in_block_comment = False
    lines = re.findall(r"[^\r\n]*(?:\r\n|\r|\n|$)", source)
    for number, line in enumerate(lines, 1):
        content = line.rstrip("\r\n")
        prefix = "\ufeff" if number == 1 and content.startswith("\ufeff") else ""
        body = content[len(prefix):]
        match = None if in_block_comment else DIRECTIVE.fullmatch(body)
        if not match:
            tag = None if in_block_comment else TAG.match(body)
            if tag and tag[1] in KEYWORDS:
                raise CaseError(f"{path}:{number}: expected ':' after {tag[1]}")
            in_block_comment = block_comment_after(body, in_block_comment)
            source_lines.append(line)
            continue
        kind, raw = match.groups()
        value = raw.strip()
        # Keep an empty source line at each removed directive.
        source_lines.append(prefix + line[len(content):])

        try:
            if kind not in KEYWORDS:
                raise ValueError(f"unknown directive {kind!r}")
            if pending and kind != "CHECK":
                raise ValueError(f"expected CHECK for SAMPLE at line {pending[0]} before {kind}")

            if kind in METADATA:
                if kind in case.metadata:
                    raise ValueError(f"duplicate {kind}")
                if kind == "SPEC":
                    ids = [item.strip() for item in value.split(",")]
                    if not all(SPEC_ID.fullmatch(item) for item in ids):
                        raise ValueError("SPEC requires comma-separated specification IDs")
                    if len(set(ids)) != len(ids):
                        raise ValueError("duplicate SPEC ID")
                elif kind == "EXPECT":
                    if value not in ("accept", "reject"):
                        raise ValueError("EXPECT requires accept or reject")
                    case.status_line = number
                elif kind in ("TOP", "CLOCK-NAME", "RESET-NAME") and not NAME.fullmatch(value):
                    raise ValueError(f"{kind} requires an identifier")
                elif kind == "RESET" and value not in ("positive", "negative"):
                    raise ValueError("RESET requires positive or negative")
                elif kind == "RESET-MODE" and value not in ("sync", "async"):
                    raise ValueError("RESET-MODE requires sync or async")
                elif kind == "TARGET" and value not in ("synth", "sim"):
                    raise ValueError("TARGET requires synth or sim")
                elif kind == "EDITION" and value not in ("1.0", "1.1"):
                    raise ValueError("EDITION requires 1.0 or 1.1")
                elif kind in ("CLOCK-PERIOD-NS", "FIRST-EDGE-NS"):
                    if not re.fullmatch(r"[0-9]+", value) or (kind == "CLOCK-PERIOD-NS" and int(value) == 0):
                        raise ValueError(f"invalid time in {kind}")
                    value = int(value)
                case.metadata[kind] = value
            elif kind in DIAGNOSTIC_MODES:
                if case.diagnostic_mode and (kind != case.diagnostic_mode or not case.diagnostics):
                    raise ValueError("incompatible diagnostic directives")
                codes = value.split()
                if value == "none" and not case.diagnostic_mode and kind != "DIAG-SUBSET":
                    codes = []
                elif not codes or not all(DIAGNOSTIC.fullmatch(code) for code in codes):
                    raise ValueError(f"{kind} requires diagnostic codes separated by whitespace")
                if not case.diagnostic_mode:
                    case.diagnostic_line = number
                case.diagnostic_mode = kind
                case.diagnostics.extend(codes)
            elif kind in ("CHECK-PORTS", "CHECK-EVENTS", "CHECK-DETAIL"):
                key = "details" if kind == "CHECK-DETAIL" else kind.removeprefix("CHECK-").lower()
                if key in case.observations:
                    raise ValueError(f"duplicate {kind}")
                parsed = json.loads(value, object_pairs_hook=unique_object, parse_constant=invalid_constant)
                case.observations[key] = validate_observation(key, [parsed] if key == "details" else parsed,
                                                              expectation=True)
                case.observation_lines[key] = number
            elif kind == "NO-DIAGNOSTIC-AT":
                if not re.fullmatch(r"[1-9][0-9]*", value):
                    raise ValueError("expected a positive NSL source line number")
                case.no_diagnostic_at.append((number, int(value)))
            elif kind == "MEMORY-FILE":
                parts = value.split()
                if (len(parts) < 2 or not re.fullmatch(r"[A-Za-z0-9_-]+\.mem", parts[0])
                        or not all(re.fullmatch(r"[0-9a-fA-F]+", word) for word in parts[1:])):
                    raise ValueError("expected a local .mem basename followed by memory words")
                if parts[0] in case.memory_files or parts[0] in case.extra_sources:
                    raise ValueError("duplicate memory file")
                case.memory_files[parts[0]] = "\n".join(parts[1:]) + "\n"
            elif kind == "EXTRA-SOURCE":
                m_es = re.match(r"([A-Za-z0-9_-]+\.(?:nsl|nsx))(?:[ \t]+(.*))?$", raw.strip())
                if not m_es:
                    raise ValueError("expected a local .nsl or .nsx basename followed by source line")
                fname = m_es.group(1)
                if fname == path.name or fname in case.memory_files:
                    raise ValueError(f"conflicting auxiliary file name {fname!r}")
                case.extra_sources.setdefault(fname, []).append(m_es.group(2) or "")
            elif kind == "CHECK":
                if pending is None:
                    raise ValueError("CHECK without a preceding SAMPLE")
                fields = signal_values(value, expected=True)
                if fields.keys() != set(pending[1]):
                    raise ValueError(f"CHECK must contain exactly the signals from SAMPLE at line {pending[0]}")
                case.checks.append((number, fields))
                pending = None
            elif kind in EVENTS:
                if first_event is None:
                    first_event = number
                if kind == "DRIVE":
                    action = {"op": "drive", "signals": signal_values(value, expected=False)}
                elif kind == "SAMPLE":
                    names = value.split()
                    if not names or not all(NAME.fullmatch(name) for name in names):
                        raise ValueError("SAMPLE requires one or more signal names")
                    if len(set(names)) != len(names):
                        raise ValueError("duplicate SAMPLE signal")
                    pending = (number, names)
                    action = {"op": "sample", "signals": names}
                else:
                    if value:
                        raise ValueError(f"{kind} takes no arguments")
                    if kind == "TICK":
                        action = {"op": "tick"}
                    else:
                        action = {"op": "reset", "active": kind == "RESET-ON"}
                case.actions.append(action)
        except ValueError as exc:
            raise CaseError(f"{path}:{number}: {exc}") from exc

    if pending:
        raise CaseError(f"{path}:{pending[0]}: SAMPLE has no CHECK")
    for key in ("SPEC", "EXPECT"):
        if key not in case.metadata:
            raise CaseError(f"{path}:1: missing {key}")
    if case.metadata["EXPECT"] == "reject" and first_event is not None:
        raise CaseError(f"{path}:{first_event}: a rejection case cannot execute simulation actions")
    case.source = "".join(source_lines)
    return case


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key {key!r}")
        result[key] = value
    return result


def invalid_constant(name):
    raise ValueError(f"invalid JSON constant {name}")


def decode_response(data, observations=()):
    # A second line, including a blank one, violates one-request/one-response.
    line = data.removesuffix(b"\n").removesuffix(b"\r")
    if not line.strip() or b"\n" in line or b"\r" in line:
        raise ValueError("expected exactly one JSON response line on stdout")
    reply = json.loads(line.decode("utf-8"), object_pairs_hook=unique_object,
                       parse_constant=invalid_constant)
    required = {"status", "diagnostics", "samples"} | set(observations)
    if not isinstance(reply, dict) or reply.keys() != required:
        raise ValueError(f"expected response fields {sorted(required)}")
    for key in observations:
        validate_observation(key, reply[key])
    if reply["status"] not in ("accept", "reject"):
        raise ValueError("status must be accept or reject")
    codes = reply["diagnostics"]
    if not isinstance(codes, list) or not all(isinstance(code, str) for code in codes):
        raise ValueError("diagnostics must be an array of strings")
    samples = reply["samples"]
    if not isinstance(samples, list):
        raise ValueError("samples must be an array of signal-value objects")
    for i, sample in enumerate(samples, 1):
        if not isinstance(sample, dict):
            raise ValueError(f"sample {i} is not a signal-value object")
        for name, value in sample.items():
            if type(value) is not int and value not in ("x", "z"):
                raise ValueError(f"sample {i}, signal {name!r}: expected a JSON integer, 'x' or 'z'")
    return reply


def matches(actual, wanted):
    if wanted == "*":
        return True
    if isinstance(wanted, tuple):
        return type(actual) is int and actual > 0 and actual.bit_length() - 1 == wanted[1]
    return actual == wanted


def events_match(wanted, actual):
    """Compare unordered occurrences, with exact counts unless a minimum was requested."""
    try:
        validate_observation("events", wanted, expectation=True)
        validate_observation("events", actual)
    except ValueError:
        return False
    timed = any("time_ns" in event for event in wanted)

    def event_key(event):
        return (event["tick"], event["kind"], event["text"], event.get("time_ns") if timed else None)

    expected_counts = Counter()
    minimums = set()
    for event in wanted:
        key = event_key(event)
        expected_counts[key] += event.get("min_count", 1)
        if "min_count" in event:
            minimums.add(key)
    actual_counts = Counter(map(event_key, actual))
    if actual_counts.keys() != expected_counts.keys():
        return False
    return all(actual_counts[key] >= n if key in minimums else actual_counts[key] == n
               for key, n in expected_counts.items())


def run_adapter(case, adapter, timeout, record):
    location = f"{case.path}:{case.status_line}"
    request = (json.dumps(case.request(), ensure_ascii=False) + "\n").encode("utf-8")
    try:
        process = subprocess.run(adapter, input=request, capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired as exc:
        raise CaseError(f"{location}: adapter timed out after {timeout:g}s") from exc
    except OSError as exc:
        raise CaseError(f"{location}: cannot start adapter: {exc}") from exc
    if record is not None:
        record["adapter_exit"] = process.returncode
    if process.returncode != 0:
        if record is not None and process.stdout:
            record["actual_raw"] = process.stdout.decode("utf-8", "replace")
        detail = process.stderr.decode("utf-8", "replace").strip()[-2000:]
        suffix = f": {detail}" if detail else ""
        raise CaseError(f"{location}: adapter exit status {process.returncode}{suffix}")
    return process.stdout


def verify(case, data, record):
    location = f"{case.path}:{case.status_line}"
    try:
        response = decode_response(data, case.request().get("observe", ()))
    except (ValueError, RecursionError) as exc:
        if record is not None:
            record["actual_raw"] = data.decode("utf-8", "replace")
        raise CaseError(f"{location}: invalid adapter response: {exc}") from exc
    if record is not None:
        record["actual"] = response
    expected = case.metadata["EXPECT"]
    if response["status"] != expected:
        raise CaseError(f"{location}: expected {expected}, got {response['status']}")
    observed_codes = response["diagnostics"]
    if case.diagnostic_mode == "DIAG-SET":
        diagnostic_match = Counter(observed_codes) == Counter(case.diagnostics)
    elif case.diagnostic_mode == "DIAG-SUBSET":
        excess = Counter(observed_codes) - Counter(case.diagnostics)
        if not observed_codes or excess:
            raise CaseError(f"{case.path}:{case.diagnostic_line}: expected a nonempty subset of "
                            f"{case.diagnostics!r}, got {observed_codes!r}")
        diagnostic_match = True
    else:
        diagnostic_match = observed_codes == case.diagnostics
    if case.diagnostic_mode and not diagnostic_match:
        raise CaseError(f"{case.path}:{case.diagnostic_line}: expected diagnostics {case.diagnostics!r}, "
                        f"got {response['diagnostics']!r}")
    if case.no_diagnostic_at and Counter(item.get("code") for item in response["details"]) != Counter(observed_codes):
        raise CaseError(f"{location}: all reported diagnostic codes must have corresponding location details")
    for instruction_line, forbidden_line in case.no_diagnostic_at:
        if any(Path(item["file"]).name == case.path.name and item["line"] == forbidden_line
               for item in response["details"]):
            raise CaseError(f"{case.path}:{instruction_line}: unexpected diagnostic on source line {forbidden_line}")
    for key, wanted in case.observations.items():
        actual = response[key]
        if key == "events":
            matched = events_match(wanted, actual)
        elif key == "details":
            def detail_matches(item, pattern):
                for field, target in pattern.items():
                    if field == "mentions":
                        if not re.search(r"\b" + re.escape(target) + r"\b", item["reason"]):
                            return False
                    elif field == "has_reason":
                        if not item["reason"].strip():
                            return False
                    elif field == "file":
                        if Path(item["file"]).name != target:
                            return False
                    elif item.get(field) != target:
                        return False
                return True
            matched = any(detail_matches(item, wanted[0]) for item in actual)
        else:
            matched = actual == wanted
        if not matched:
            raise CaseError(f"{case.path}:{case.observation_lines[key]}: expected {key} {wanted!r}, got {actual!r}")

    samples = response["samples"]
    if len(samples) != len(case.checks):
        missing = min(len(samples), len(case.checks) - 1)
        number = case.checks[missing][0] if case.checks else case.status_line
        raise CaseError(f"{case.path}:{number}: expected {len(case.checks)} samples, got {len(samples)}")
    for index, ((number, fields), sample) in enumerate(zip(case.checks, samples), 1):
        location = f"{case.path}:{number}: sample {index}"
        if fields.keys() != sample.keys():
            raise CaseError(f"{location}: expected signals {list(fields)}, got {list(sample)}")
        for name, wanted in fields.items():
            if not matches(sample[name], wanted):
                display = f"msb({wanted[1]})" if isinstance(wanted, tuple) else str(wanted)
                raise CaseError(f"{location}: {name}: expected {display}, got {sample[name]!r}")


def case_expectations(case):
    checks = []
    for number, fields in case.checks:
        signals = {name: (f"msb({value[1]})" if isinstance(value, tuple) else value)
                   for name, value in fields.items()}
        checks.append({"line": number, "signals": signals})
    return {"status": case.metadata["EXPECT"], "diagnostics": case.diagnostics if case.diagnostic_mode else None,
            "diagnostic_mode": case.diagnostic_mode or None, "no_diagnostic_at": case.no_diagnostic_at,
            "checks": checks, **case.observations}


def write_report(destination, report):
    # Replace an existing report only once the entire new JSON document is on disk.
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=destination.parent,
                                     delete=False) as output:
        temp_path = Path(output.name)
        try:
            json.dump(report, output, indent=2, ensure_ascii=True, allow_nan=False)
            output.write("\n")
            output.close()
            os.replace(temp_path, destination)
        finally:
            temp_path.unlink(missing_ok=True)


def discover(paths):
    found = {}
    for path in paths:
        if path.is_dir():
            files = sorted(p for p in path.rglob("*.nsx") if p.is_file())
            if not files:
                raise ValueError(f"{path}: no .nsx cases found")
        elif path.is_file() and path.suffix == ".nsx":
            files = [path]
        else:
            raise ValueError(f"{path}: expected a .nsx file or directory")
        for item in files:
            key = item.resolve()
            if key in found:
                raise ValueError(f"{item}: case selected twice")
            found[key] = item
    return found.values()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", type=Path, nargs="+", help=".nsx files or case directories")
    parser.add_argument("-j", "--jobs", type=int, default=1, metavar="N",
                        help="run adapter checks in parallel using N worker threads")
    parser.add_argument("--timeout", type=float, default=10.0, metavar="SECONDS")
    parser.add_argument("--report", type=Path, metavar="FILE", help="save a JSON report, including failures")
    parser.add_argument("--engine-version", metavar="TEXT", help="identify the tested implementation in the report")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--lint", action="store_true", help="validate directives without executing NSL")
    mode.add_argument("--actual", metavar="FILE", help="compare a single case with a recorded response (- for stdin)")
    mode.add_argument("--adapter", nargs=argparse.REMAINDER, help="adapter command and arguments (last option)")
    args = parser.parse_args()
    if args.adapter == []:
        parser.error("--adapter requires a command")
    if args.jobs < 1:
        parser.error("--jobs must be >= 1")
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("--timeout must be a finite positive number")
    try:
        paths = discover(args.paths)
    except (ValueError, OSError) as exc:
        parser.error(str(exc))

    if args.actual is not None and len(paths) != 1:
        parser.error("--actual requires exactly one .nsx case")
    mode_name = "lint" if args.lint else ("actual" if args.actual is not None else "adapter")
    records = []
    if args.report is not None:
        inputs = {path.resolve() for path in paths}
        inputs.add(Path(__file__).resolve())
        if args.actual not in (None, "-"):
            inputs.add(Path(args.actual).resolve())
        if args.report.resolve() in inputs:
            parser.error("--report must differ from input files and the runner")

    def evaluate_one(path):
        record = None
        if args.report is not None:
            record = {"path": str(path), "mode": mode_name, "spec": [], "actions": [],
                      "expected": None, "actual": None, "verdict": None, "reason": None}
        try:
            case = read_case(path)
            if record is not None:
                record.update(spec=[item.strip() for item in case.metadata["SPEC"].split(",")],
                              top=case.metadata.get("TOP"), reset=case.metadata.get("RESET", "positive"),
                              actions=case.actions, expected=case_expectations(case))
                request = case.request()
                record["source_sha256"] = hashlib.sha256(case.source.encode("utf-8")).hexdigest()
                record["active_edge"] = "rising"
                record["reset_mode"] = case.metadata.get("RESET-MODE", "async")
                if case.memory_files:
                    record["memory_base"] = "."
                for key in ("config", "files", "extra_sources", "observe"):
                    if key in request:
                        record[key] = request[key]
            if args.adapter is not None:
                verify(case, run_adapter(case, args.adapter, args.timeout, record), record)
            elif args.actual is not None:
                data = sys.stdin.buffer.read() if args.actual == "-" else Path(args.actual).read_bytes()
                verify(case, data, record)
            if record is not None:
                record["verdict"] = "linted" if args.lint else "passed"
            return record, None
        except (CaseError, OSError) as exc:
            if record is not None:
                record.update(verdict="failed", reason=str(exc))
            return record, str(exc)

    paths = list(paths)
    count = len(paths)
    failures = 0
    if args.jobs > 1 and args.adapter is not None:
        with ThreadPoolExecutor(max_workers=args.jobs) as pool:
            results = list(pool.map(evaluate_one, paths))
    else:
        results = [evaluate_one(path) for path in paths]

    for record, err in results:
        if record is not None:
            records.append(record)
        if err is not None:
            print(err, file=sys.stderr)
            failures += 1
    if args.report is not None:
        report = {"mode": mode_name, "engine_version": args.engine_version, "adapter": args.adapter,
                  "actual_source": args.actual, "total": count, "failed": failures, "cases": records}
        try:
            write_report(args.report, report)
        except OSError as exc:
            print(f"cannot write report {args.report}: {exc}", file=sys.stderr)
            return 1
    label = "linted" if args.lint else "checked"
    print(f"{count} case(s) {label}, {failures} failed")
    return int(failures != 0)


if __name__ == "__main__":
    sys.exit(main())
