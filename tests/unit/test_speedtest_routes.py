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
assert 'https_server.resource["^/actions/speedtest/internet$"]["GET"] = [&speedtest_worker]' in source

down = method(source, "void speedTestDown(")
up = method(source, "void speedTestUp(")
helper = method(source, "begin_speed_test(const resp_https_t")
for needle in (
    "has_client_perm(",
    "PERM::_allow_view",
    "speedtest::admission().try_begin(rtsp_stream::get_all_session_uuids().size(),",
    "client_error_conflict",
    "client_error_too_many_requests",
):
    assert needle in helper, f"begin_speed_test lacks {needle}"
for name, body in (("speedTestDown", down), ("speedTestUp", up)):
    assert "begin_speed_test(" in body, f"{name} skips begin_speed_test"

internet = method(source, "void speedTestInternet(")
assert "begin_speed_test(" in internet, "speedTestInternet skips begin_speed_test"
assert "std::jthread" in internet
assert "run_internet_test(" in internet

# Reject an oversized upload before it can take the admission slot, and before the body is read.
assert "client_error_payload_too_large" in up
assert "request->content.size() > speedtest::up_max_bytes" in up
assert up.index("request->content.size() > speedtest::up_max_bytes") < up.index("begin_speed_test(")
assert "request->content.string(" not in up

assert '"Content-Length"' in down
assert "response->send(" in method(source, "void sendSpeedTestChunk(")

assert 'https_server.resource["^/actions/speedtest/cancel$"]["POST"] = speedTestCancel;' in source
assert 'http_server.resource["^/actions/speedtest/' not in source
cancel = method(source, "void speedTestCancel(")
assert "get_verified_cert(request)" in cancel and "PERM::_allow_view" in cancel
assert "speedtest::admission().cancel(client->uuid)" in cancel
assert "parse_query_string" not in cancel
assert "speedtest_worker.join()" in source
assert "CURLOPT_SSL_VERIFYPEER, 1L" in source
assert "CURLOPT_SSL_VERIFYHOST, 2L" in source
assert "CURLOPT_FOLLOWLOCATION, 0L" in source
assert "CURLOPT_MAX_SEND_SPEED_LARGE" in source and "CURLOPT_MAX_RECV_SPEED_LARGE" in source
report = method(source, "void getStreamingCheck(")
assert "stream_check::authorized(" in report
assert "stream::video_observation(client->uuid)" in report
assert "parse_query_string" not in report
