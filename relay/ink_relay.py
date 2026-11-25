# /// script
# requires-python = ">=3.11"
# dependencies = ["anthropic>=2.13"]
# ///
"""Ink Handheld relay: the home-network service behind the handheld's Server app.

The ESP32 cannot run agent-runner or hold an API key safely, so this small HTTP
service does that work and answers with short plain-text lines the firmware can
parse without a JSON library.

  GET  /ink/status   status lines (see FORMAT below)
  POST /ink/ask      body = a question id from an ASK line; answer is plain text

Every request needs the header  Authorization: Bearer <INK_TOKEN>.

FORMAT of /ink/status, one record per line, fields separated by '|':
  TIME|<HH:MM>
  SITE|<name>|OK or DOWN|<detail>
  RUN|<project>|<state>|<detail>
  NEED|<project>|<what waits on you>
  ASK|<id>|<menu label>
All text is ASCII so the e-paper's built-in font can draw it.

Configuration (environment variables):
  INK_TOKEN      required; shared secret, also entered on the handheld's Sync page
  INK_PORT       default 8787
  INK_BIND       default 0.0.0.0 (the handheld reaches it over home Wi-Fi)
  INK_PROJECTS   colon-separated agent-runner repos; default: every folder with a
                 runner.toml up to three levels under $HOME (skipping ~/runs and dot folders)
  INK_SITES      comma-separated name=url health checks
  ANTHROPIC_API_KEY (or any credential the Anthropic SDK resolves) for Ask Claude

Run:  INK_TOKEN=... uv run relay/ink_relay.py
"""

from __future__ import annotations

import hmac
import re
import os
import subprocess
import sys
import time
import unicodedata
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import anthropic

MODEL = "claude-opus-5-5"
HOME = Path.home()

DEFAULT_SITES = (
    "goodcircle=https://goodcircle.madebyian.dev/health,"
    "lace=https://lace.madebyian.dev/health"
)

# Questions offered on the handheld. The joystick cannot type, so these are the menu.
QUESTIONS = {
    "needs": ("What needs me?", "List what is waiting on me across the projects and what to do about each, most urgent first."),
    "today": ("What landed today?", "Summarize what the agents finished or got stuck on today, per project."),
    "health": ("Is the server healthy?", "Is the home server healthy right now? Point out anything down or slow."),
    "next": ("What should I do next?", "Given all of this, what is the single most useful thing for me to do next, and why?"),
}

SYSTEM_PROMPT = (
    "You answer questions for Ian on a small black-and-white e-paper handheld "
    "(about 64 characters by 12 lines per page). Reply in plain ASCII text only: no "
    "markdown, no bullets made of symbols other than '-', no emoji. Be direct and keep "
    "the whole answer under 120 words. Base the answer only on the status data provided; "
    "if the data does not say, say so."
)


NEEDS_SUMMARY = re.compile(r"^\d+ things? needs? you$")


def ascii_text(s: str) -> str:
    """Fold text to printable ASCII for the e-paper font."""
    s = s.replace("…", "...").replace("·", "-").replace("—", "-").replace("–", "-")
    s = s.replace("‘", "'").replace("’", "'").replace("“", '"').replace("”", '"')
    s = unicodedata.normalize("NFKD", s).encode("ascii", "ignore").decode("ascii")
    return "".join(c if c == "\n" or 32 <= ord(c) < 127 else " " for c in s)


def field(s: str) -> str:
    """One status-line field: ASCII, no separators or newlines."""
    return ascii_text(s).replace("|", "/").replace("\n", " ").strip()


def discover_projects() -> list[Path]:
    env = os.environ.get("INK_PROJECTS")
    if env:
        return [Path(p).expanduser() for p in env.split(":") if p]
    found = []
    for depth in ("*", "*/*", "*/*/*"):
        for toml in HOME.glob(f"{depth}/runner.toml"):
            rel = toml.relative_to(HOME).parts
            if rel[0] == "runs" or any(part.startswith(".") for part in rel):
                continue
            found.append(toml.parent)
    return sorted(set(found))


def parse_sites() -> list[tuple[str, str]]:
    out = []
    for item in os.environ.get("INK_SITES", DEFAULT_SITES).split(","):
        if "=" in item:
            name, url = item.split("=", 1)
            out.append((name.strip(), url.strip()))
    return out


def check_site(name: str, url: str) -> str:
    start = time.monotonic()
    try:
        req = urllib.request.Request(url, headers={"User-Agent": "ink-relay"})
        with urllib.request.urlopen(req, timeout=6) as resp:
            ms = int((time.monotonic() - start) * 1000)
            ok = 200 <= resp.status < 300
            return f"SITE|{field(name)}|{'OK' if ok else 'DOWN'}|{ms} ms" + ("" if ok else f" HTTP {resp.status}")
    except Exception as exc:  # timeouts, DNS, TLS and HTTP errors all mean "down" here
        return f"SITE|{field(name)}|DOWN|{field(type(exc).__name__)}"


def runner(project: Path, *args: str) -> str:
    try:
        done = subprocess.run(
            ["agent-runner", *args], cwd=project, capture_output=True, text=True, timeout=20
        )
        return (done.stdout or done.stderr).strip()
    except (OSError, subprocess.TimeoutExpired) as exc:
        return f"error: {type(exc).__name__}"


def project_lines(project: Path) -> list[str]:
    name = field(project.name)
    # `status` may open with a "<project> needs you:" block of indented lines; the run
    # state line ("no run is up", or what the run is doing) comes after it.
    status = [
        line for line in runner(project, "status").splitlines()
        if line.strip() and not line.startswith(" ") and not line.endswith("needs you:")
    ]
    first = status[0] if status else "no status"
    state = "idle" if "no run is up" in first else ("error" if first.startswith("error") else "running")
    detail = status[1] if len(status) > 1 and state == "idle" else first
    lines = [f"RUN|{name}|{state}|{field(detail)}"]
    for need in runner(project, "needs").splitlines():
        need = need.strip()
        if need and need != "Nothing needs you" and not NEEDS_SUMMARY.match(need):
            lines.append(f"NEED|{name}|{field(need)}")
    return lines


def gather_status() -> list[str]:
    sites = parse_sites()
    projects = discover_projects()
    with ThreadPoolExecutor(max_workers=8) as pool:
        site_jobs = [pool.submit(check_site, n, u) for n, u in sites]
        project_jobs = [pool.submit(project_lines, p) for p in projects]
        lines = [time.strftime("TIME|%H:%M")]
        lines += [j.result() for j in site_jobs]
        for j in project_jobs:
            lines += j.result()
    lines += [f"ASK|{qid}|{label}" for qid, (label, _) in QUESTIONS.items()]
    return lines


def ask_claude(question_id: str) -> str:
    if question_id not in QUESTIONS:
        return "Unknown question."
    label, prompt = QUESTIONS[question_id]

    context = ["Current status:", *gather_status()]
    if question_id in ("today", "next", "needs"):
        for project in discover_projects():
            since = runner(project, "since", "today")
            context.append(f"\nagent-runner since today in {project.name}:\n{since[:4000]}")

    try:
        client = anthropic.Anthropic()
        response = client.beta.messages.create(
            model=MODEL,
            max_tokens=8000,
            thinking={"type": "adaptive"},
            output_config={"effort": "low"},
            betas=["server-side-fallback-2026-07-01"],
            fallbacks="default",
            system=SYSTEM_PROMPT,
            messages=[{"role": "user", "content": "\n".join(context) + f"\n\nQuestion: {prompt}"}],
        )
    except anthropic.AuthenticationError:
        return "Relay has no valid Anthropic API key. Set ANTHROPIC_API_KEY where the relay runs."
    except TypeError as exc:
        if "authentication" not in str(exc):
            raise
        # The SDK found no credential at all.
        return "Relay has no Anthropic API key. Set ANTHROPIC_API_KEY where the relay runs."
    except anthropic.RateLimitError:
        return "Claude is rate limited right now. Try again in a minute."
    except anthropic.APIStatusError as exc:
        return f"Claude API error {exc.status_code}."
    except anthropic.APIConnectionError:
        return "Relay could not reach the Claude API."

    if response.stop_reason == "refusal":
        return "Claude declined to answer that."
    text = "".join(b.text for b in response.content if b.type == "text").strip()
    return ascii_text(text) or "Claude returned no text."


class Handler(BaseHTTPRequestHandler):
    server_version = "ink-relay"

    def _authorized(self) -> bool:
        expected = f"Bearer {os.environ['INK_TOKEN']}"
        return hmac.compare_digest(self.headers.get("Authorization", ""), expected)

    def _send(self, code: int, body: str) -> None:
        data = body.encode("ascii", "replace")
        self.send_response(code)
        self.send_header("Content-Type", "text/plain; charset=us-ascii")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self) -> None:
        if not self._authorized():
            return self._send(401, "ERR|unauthorized")
        if self.path == "/ink/status":
            return self._send(200, "\n".join(gather_status()) + "\n")
        self._send(404, "ERR|not found")

    def do_POST(self) -> None:
        if not self._authorized():
            return self._send(401, "unauthorized")
        if self.path != "/ink/ask":
            return self._send(404, "not found")
        length = min(int(self.headers.get("Content-Length") or 0), 64)
        question_id = self.rfile.read(length).decode("ascii", "ignore").strip()
        self._send(200, ask_claude(question_id))

    def log_message(self, fmt: str, *args) -> None:
        sys.stderr.write(f"{self.log_date_time_string()} {self.address_string()} {fmt % args}\n")


def main() -> None:
    token = os.environ.get("INK_TOKEN", "")
    if len(token) < 16:
        sys.exit("Set INK_TOKEN to a random secret of at least 16 characters (e.g. `openssl rand -hex 16`).")
    host = os.environ.get("INK_BIND", "0.0.0.0")
    port = int(os.environ.get("INK_PORT", "8787"))
    print(f"ink-relay on {host}:{port}; projects: {', '.join(p.name for p in discover_projects()) or 'none'}")
    ThreadingHTTPServer((host, port), Handler).serve_forever()


if __name__ == "__main__":
    main()
