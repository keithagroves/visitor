#!/bin/bash
# Make the galaxy: src/world/galaxy_table.inc, from the design in galaxy_gen.py.
#
#   tools/galaxy_build.sh [preview.png]
#
# The design is turned into stars, the stars are checked (galaxy_check.cpp), and
# any that no drive could ever reach are taken out (their cells are listed in
# tools/galaxy_prune.txt and left empty next time round) until none are left.
# Running it again with the same galaxy_gen.py and galaxy_prune.txt gives the
# same table. After changing the design, empty galaxy_prune.txt first.
#
# THE TABLE IS THE MAP EVERY PLAYER SHARES: a new one moves every star. Systems
# keep their contents and their names (those go by seed), but what is in reach
# of what changes for everyone.
set -e
cd "$(dirname "$0")/.."
CHECK="${TMPDIR:-/tmp}/galaxy_check"
touch tools/galaxy_prune.txt
for round in 1 2 3 4 5 6 7 8 9 10 11 12; do
    python3 tools/galaxy_gen.py "$@"
    c++ -std=c++17 -O2 -Isrc/world tools/galaxy_check.cpp src/world/galaxy.cpp -o "$CHECK"
    set +e
    "$CHECK" "$CHECK.stranded"
    result=$?
    set -e
    if [ $result -eq 0 ]; then echo "The galaxy is as designed."; exit 0; fi
    if [ $result -ne 2 ]; then echo "The galaxy is not as designed (see above): change galaxy_gen.py."; exit 1; fi
    cat "$CHECK.stranded" >> tools/galaxy_prune.txt
    sort -n -u tools/galaxy_prune.txt -o tools/galaxy_prune.txt
    echo "round $round: emptied $(wc -l < "$CHECK.stranded" | tr -d ' ') cells, going again"
done
echo "Still stranded stars after 12 rounds."
exit 1
