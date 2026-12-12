---
name: Bug report
about: Something in Ped War is broken or behaves unexpectedly
title: ''
labels: bug
assignees: ''
---

**What happened**
A clear description of the problem.

**What you expected**
What should have happened instead.

**Steps to reproduce**
1.
2.
3.

**Versions**
- Ped War version (from the release zip or the Addons > Ped War page):
- Kerosene version and where it came from (official release, or the
  with-Kerosene zip from this repo):
- Emulator and version (LarpCity / ViceHook / darner / other):
- Windows version:

**Log**
Attach or paste the `ViceHook.log` lines that start with `pedwar:` from around
the problem. The addon writes every event through Kerosene's log with that
prefix, and the lines usually identify the war, spawn, transport or cleanup path
that failed. If the game crashed, also attach the crash log or dump if you have
one.

```
paste pedwar: lines here
```

**Settings**
Ped War settings that matter for the report (intensity, zone radius, formation,
waves, escalation, transport toggles, role, caps). Saved settings live in
Kerosene's `values.ini`.

**Anything else**
Screenshots, a clip, or other mods/addons that were loaded at the time.
