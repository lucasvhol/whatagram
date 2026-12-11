#!/usr/bin/env sh
# Captures the first-run wizard's steps 3-6 in every theme, scale and size
# (see wizard-shots.ps1, which does the work). Renders offscreen by default,
# so no windows appear. Same arguments, e.g.:
#   tools/wizard-shots.sh -ExePath out/build/app/RelWithDebInfo/Whatagram.exe -OutDir docs/wizard/p2
exec pwsh -NoProfile -File "$(dirname "$0")/wizard-shots.ps1" "$@"
