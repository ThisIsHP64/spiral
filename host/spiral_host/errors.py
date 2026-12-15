"""shared exception type so callers can tell format problems from os errors."""


class FormatError(Exception):
    """raised when input data does not match the structure a reader expects."""
