"""Pack names are literal Windows filenames, including when built on another OS."""

import re


def validate_pack_name(name: str) -> str:
    if not re.fullmatch(r"[\w-](?:[\w .-]*[\w-])?", name) or re.fullmatch(
        r"CON|PRN|AUX|NUL|(?:COM|LPT)[1-9¹²³]", name.split(".", 1)[0].rstrip(), re.IGNORECASE
    ):
        raise ValueError("expected a literal pack name without directories or reserved device names")
    return name
