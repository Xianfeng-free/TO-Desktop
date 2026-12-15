# Security Policy

Atrium hides and restores the Windows taskbar, captures the screen for its glass effect and hosts tray icon messages, so security and privacy issues matter even at the prototype stage.

## Reporting a vulnerability

Please use GitHub's **private vulnerability reporting** (Security → Report a vulnerability) instead of a public issue. Include the Windows build, steps to reproduce and the impact you observed. You can expect an initial response within seven days.

## Scope

- Screen content leaving the GPU or being written to disk without the user's action.
- Ways for another process to drive Atrium's named pipes or tray bridge.
- Situations where the Windows taskbar is left hidden or unusable.
- Privilege boundaries around the optional `AtriumIndexer` Windows service:
  - By default, Atrium runs without installing any Windows service or requesting administrator privileges.
  - When the user explicitly enables Spotlight Enhanced Search (or upgrades/uninstalls it), `AtriumIndexer.exe` installs/removes the `AtriumIndexer` service running as `NT AUTHORITY\SYSTEM` (`LocalSystem`) under `%ProgramFiles%\Atrium\Indexer\AtriumIndexer.exe`.
  - The service reads NTFS MFT/USN records locally and exposes queries over `\\.\pipe\AtriumIndexer` using a restricted DACL (non-admin clients have read/write access without `FILE_CREATE_PIPE_INSTANCE`) and strict bounds-checked binary protocol frames.
  - The standard-user `Atrium.exe` client verifies that the connected server process of `\\.\pipe\AtriumIndexer` runs as `NT AUTHORITY\SYSTEM` before trusting results.
