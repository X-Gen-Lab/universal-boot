"""Forward one HIL adapter request to an explicitly configured HTTPS station."""
import argparse
import json
import os
import sys
from urllib.error import URLError
from urllib.parse import urlsplit
from urllib.request import HTTPRedirectHandler, Request, build_opener


class NoRedirect(HTTPRedirectHandler):
    """A power-control request and its token belong to one station."""

    def redirect_request(self, *args, **kwargs):
        return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", required=True, help="exact station RPC HTTPS URL")
    parser.add_argument("--timeout", type=int, default=60)
    args = parser.parse_args()
    endpoint = urlsplit(args.url)
    if (endpoint.scheme != "https" or not endpoint.hostname or endpoint.username
            or endpoint.password or endpoint.query or endpoint.fragment or not 1 <= args.timeout <= 590):
        parser.error("expected HTTPS station URL and bounded timeout")
    try:
        payload = sys.stdin.buffer.read(2 * 1024 * 1024 + 1)
        if len(payload) > 2 * 1024 * 1024 or json.loads(payload)["action"] not in ("identify", "capture"):
            raise ValueError("invalid station request")
        headers = {"Content-Type": "application/json", "Accept": "application/json"}
        token = os.environ.get("UFF_HIL_TOKEN")
        if token:
            headers["Authorization"] = "Bearer " + token
        req = Request(args.url, method="POST", headers=headers, data=payload)
        with build_opener(NoRedirect()).open(req, timeout=args.timeout) as response:
            data = response.read(4 * 1024 * 1024 + 1)
        if len(data) > 4 * 1024 * 1024:
            raise ValueError("oversized station response")
        sys.stdout.buffer.write(data)
    except (KeyError, TypeError, ValueError, OSError, URLError) as error:
        parser.exit(2, f"{error}\n")


if __name__ == "__main__":
    main()
