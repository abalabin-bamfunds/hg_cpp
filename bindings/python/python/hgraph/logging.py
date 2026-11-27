"""Configuration for the native HG logging backend."""

from ._hg import logging as _native_logging

Config = _native_logging.Config
Level = _native_logging.Level
initialize = _native_logging.initialize
set_level = _native_logging.set_level
level = _native_logging.level
enabled = _native_logging.enabled
flush = _native_logging.flush

__all__ = ["Config", "Level", "initialize", "set_level", "level", "enabled", "flush"]
