"""Module entry point for `python -m hd_asset_pipeline`."""

import sys

from .cli import main

if __name__ == "__main__":
    raise SystemExit(main())
