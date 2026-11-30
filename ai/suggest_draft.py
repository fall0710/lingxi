"""DeepSeek suggestDraft adapter. Reads and writes UTF-8 JSON Lines on standard streams."""

import json
import os
import re
import sys
from http.client import HTTPException
from urllib.error import HTTPError, URLError
from urllib.request import HTTPRedirectHandler, Request, build_opener

from ai.contract import (
    MAX_MESSAGE_BYTES, MODEL, REPORT_STEPS, SCHEMA_VERSION, ContractError, decode_json,
    parse_request, valid_id, validate_proposal,
)

ENDPOINT = "https://api.deepseek.com/chat/completions"
NETWORK_TIMEOUT = 20
BEARER_TOKEN = re.compile(r"[A-Za-z0-9._~+/\-]{1,256}={0,4}")


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


urlopen = build_opener(NoRedirect()).open


class ProviderError(Exception):
    def __init__(self, code, http_status=None):
        super().__init__(code)
        self.code = code
        self.http_status = http_status


def query_deepseek(request, token):
    roles = [
        {"role": role.name, "check": role.check, "parameterType": role.parameter_type}
        for role in REPORT_STEPS.values()
    ]
    instruction = (
        "Return one JSON object with a steps array, in Chinese. Give short labels using letters, numbers, "
        "spaces and Chinese text. Copy each stepId from the supplied JSON. The optional check must exactly "
        "match its role. Suggest parameter only when parameterType is present, as "
        '{"type":"date","source":"runtime"} or {"type":"enum","source":"runtime"}. '
        "Do not guess defaults, events, actions, or selectors. A step with observed=false is unverified. "
        'Example JSON: {"steps":[{"stepId":"query","label":"查询报表","check":"freshResult"}]}. '
        "Valid role definitions: " + json.dumps(roles, ensure_ascii=False)
    )
    return validate_proposal(complete_json(instruction, {"steps": request["steps"]}, token), request)


def complete_json(instruction, data, token, *, max_tokens=700):
    if not BEARER_TOKEN.fullmatch(token):
        raise ProviderError("apiKeyInvalid")
    body = {
        "model": MODEL,
        "messages": [
            {"role": "system", "content": instruction},
            {"role": "user", "content": json.dumps(data, ensure_ascii=False)},
        ],
        "thinking": {"type": "disabled"},
        "response_format": {"type": "json_object"},
        "max_tokens": max_tokens,
    }
    outbound = Request(
        ENDPOINT, data=json.dumps(body, ensure_ascii=False).encode("utf-8"),
        headers={"Authorization": "Bearer " + token, "Content-Type": "application/json"}, method="POST",
    )
    try:
        with urlopen(outbound, timeout=NETWORK_TIMEOUT) as response:
            data = decode_json(response.read(MAX_MESSAGE_BYTES + 1))
    except HTTPError as error:
        status = error.code
        error.close()
        codes = {401: "providerAuthFailed", 402: "providerBalanceRequired",
                 403: "providerAuthFailed", 429: "providerRateLimited"}
        raise ProviderError(codes.get(status, "providerRejected" if status < 500 else "providerUnavailable"),
                            status) from None
    except TimeoutError:
        raise ProviderError("providerTimeout") from None
    except URLError as error:
        raise ProviderError("providerTimeout" if isinstance(error.reason, TimeoutError)
                            else "providerUnavailable") from None
    except (OSError, HTTPException):
        raise ProviderError("providerUnavailable") from None

    try:
        choice = data["choices"][0]
        if choice["finish_reason"] != "stop":
            raise ContractError("incompleteCompletion")
        content = choice["message"]["content"]
        if not isinstance(content, str):
            raise ContractError("invalidCompletion")
        return decode_json(content)
    except (KeyError, IndexError, TypeError) as error:
        raise ContractError("invalidCompletion") from error


def respond(line):
    result = {"schemaVersion": SCHEMA_VERSION, "requestId": ""}
    try:
        request = decode_json(line)
        if isinstance(request, dict) and valid_id(request.get("requestId")):
            result["requestId"] = request["requestId"]
        request = parse_request(request)
    except ContractError:
        return {**result, "event": "suggestDraftError", "code": "invalidRequest"}
    token = os.environ.get("DEEPSEEK_API_KEY", "").strip()
    if not token:
        return {**result, "event": "suggestDraftError", "code": "apiKeyMissing"}
    try:
        proposal = query_deepseek(request, token)
    except ContractError:
        return {**result, "event": "suggestDraftError", "code": "invalidProposal"}
    except ProviderError as error:
        failure = {**result, "event": "suggestDraftError", "code": error.code}
        if error.http_status is not None:
            failure["httpStatus"] = error.http_status
        return failure
    return {**result, "event": "draftSuggested", "provider": "deepseek", "model": MODEL, "proposal": proposal}


def main():
    while line := sys.stdin.buffer.readline(MAX_MESSAGE_BYTES + 1):
        complete = len(line) <= MAX_MESSAGE_BYTES and line.endswith(b"\n")
        response = respond(line) if complete else {
            "schemaVersion": SCHEMA_VERSION, "requestId": "", "event": "suggestDraftError", "code": "invalidRequest",
        }
        sys.stdout.buffer.write(json.dumps(response, ensure_ascii=False).encode("utf-8") + b"\n")
        sys.stdout.buffer.flush()
        if not complete:
            return


if __name__ == "__main__":
    main()
