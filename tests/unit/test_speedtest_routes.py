"""Source contract for the host speed-test endpoints in src/nvhttp.cpp."""

from pathlib import Path
import sys


def method(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 1
    for end in range(opening + 1, len(source)):
        depth += (source[end] == "{") - (source[end] == "}")
        if depth == 0:
            return source[start:end + 1]
    raise ValueError(signature)


source = (Path(sys.argv[1]).resolve() / "src/nvhttp.cpp").read_text()

assert 'https_server.resource["^/actions/speedtest/down$"]["GET"] = speedTestDown;' in source
assert 'https_server.resource["^/actions/speedtest/up$"]["POST"] = speedTestUp;' in source

down = method(source, "void speedTestDown(")
up = method(source, "void speedTestUp(")
for name, body in (("speedTestDown", down), ("speedTestUp", up)):
    for needle in (
        "has_client_perm(",
        "PERM::_allow_view",
        "speedtest::admission().try_begin(rtsp_stream::get_all_session_uuids().size(),",
        "client_error_conflict",
        "client_error_too_many_requests",
    ):
        assert needle in body, f"{name} lacks {needle}"

# Reject an oversized upload before the body is read.
assert "request->content.size() > speedtest::up_max_bytes" in up
assert "request->content.string(" not in up

assert '"Content-Length"' in down
assert "response->send(" in method(source, "void sendSpeedTestChunk(")
