# 0157. Crash reports from servers in containers

- Status: Accepted
- Date: 2026-12-27

## Context

A crashed game leaves a report ([ADR 0019](0019-crash-reports.md)), but a dedicated server in its
container ([ADR 0117](0117-dedicated-servers.md)) left none. Reports go to `crash_reports` in the
folder the program starts from, and the container's user can write only to `/server/data`. The
server ran without crash reports, saying so in its log.

The report alone wouldn't have been enough. On Linux it gives offsets in the program, which the
program's debug information turns into functions and lines. The image's build made that information,
then stripped it and threw it away.

## Decision

- **The image keeps reports in `/server/data/crash_reports`**, in the volume that keeps the
  server's key. Its entry point gives `crash_report.directory`, as it gives the health file, so a
  setting after the image's name still changes it.
- **A `symbols` stage in `tools/server/Dockerfile`** holds the debug information alone,
  `server.debug`. The same build command with `--target symbols --output symbols` writes it. Docker
  takes it from the build it just made, so it is that image's.
- **The relay in `tools/online/production` gets a volume**, as the servers have, so that its reports
  outlive its container too.
- **CI crashes a server**, takes the report from its volume, and checks that the symbols name the
  function and line.

## Rejected

- **Reports in the data folder on every headless server**: a server run without a container can
  usually write where it starts, and its reports would move for no gain.
- **The symbols in the image**: many times the server's size, on every machine that runs it.
- **The report in the container's log too**: the log already has the lines before the crash, its
  reason and the report's path, and a report is about eighty lines.

## Consequences

- Games get this by building their server with this version. Their files don't change.
- Whoever builds an image keeps its symbols, one file for each image that players use. Another
  build's don't fit.
- Without a volume, reports last until the container is removed.
- A server that crashes at every start leaves a report each time. Nothing deletes old ones.
