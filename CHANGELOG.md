# Changelog

All notable changes to this project will be documented in this file.

## [Unreleased]
### Fixed
- Respect `XDG_CONFIG_HOME` for application configuration and session data.

## [v1.2.0] - 2026-12-03
### Added
- Added Ctrl+ +/- to Increase/Descrease font size
- Added split viewer changes for binary/lib compare
- Added binary and library compare option for symbols and default MD5 compare for non text files
### Fixed
- Fixed tree missing row leaders.
- Fixed flatpak issue for cpp_demangle
- Fixed flatpak packaging for LIEF dependency
- Fixed log permissions

## [v1.1.9] - 2026-11-16
### Fixed
- fix for windows binary compare
- fix for windows structure compare added
- fix for windows lief issue
- fixed light theme and menu style options
- fixed multi select folder item and actions, fixed menu grouping and icons for diff and copy folder, windows lief build failure