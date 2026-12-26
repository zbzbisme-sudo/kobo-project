#!/bin/sh
# Boot shim invoked by /etc/init.d/ssh -> delegates to unified kobo-ctl.sh
BASE=/mnt/onboard/.adds/kobo-dashboard-web
/bin/sh "$BASE/kobo-ctl.sh" start-ssh
/bin/sh "$BASE/kobo-ctl.sh" start-web
