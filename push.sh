#!/bin/bash
# push.sh MESSAGE: patches from the working copies, commit, push, wait for the build, fetch the DLLs into ../dll/<short sha>
cd "$(dirname "$0")"; git -C ../ds diff 422b688 > patches/ds.patch; git -C ../n64 diff 8623e49 > patches/n64.patch
git add -A; git commit -qm "$1

Co-Authored-By: Claude Code <noreply@anthropic.com>"; git push -q origin HEAD; s=$(git rev-parse HEAD); R=rodolfo-vr/RetroArch
gh workflow run xbox-uwp.yml -R $R --ref $(git branch --show-current); sleep 4
for i in $(seq 40); do id=$(gh run list -R $R --commit $s --json databaseId -q '.[0].databaseId'); [ -n "$id" ] && break; sleep 3; done
while :; do x=$(gh run view $id -R $R --json status,conclusion -q '.status+" "+.conclusion'); case "$x" in completed*) break;; esac; sleep 10; done; echo "run $id $x"
[ "$x" = "completed success" ] || gh run view $id -R $R --log-failed | cut -f3- | cut -c30-250 | grep -iE "error|undefined" | head -20
D=../dll/${s:0:7}; mkdir -p $D; gh run download $id -R $R -D $D; ls $D/*/*.dll; echo $D
