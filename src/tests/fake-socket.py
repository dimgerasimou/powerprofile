#!/usr/bin/env python3
# See LICENSE file for copyright and license details.
#
# Stands in for powerprofile.socket: listens on PATH and, like Accept=yes,
# runs `PROGRAM serve` for each connection, with the connection as its
# stdin and stdout and stderr to LOG.
#
# usage: fake-socket.py PATH PROGRAM LOG

import os
import socket
import subprocess
import sys

path, program, log = sys.argv[1:4]
if os.path.exists(path):
    os.unlink(path)

srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
srv.bind(path)
srv.listen(8)
print("ready", flush=True)

with open(log, "a") as err:
    while True:
        conn, _ = srv.accept()
        subprocess.run([program, "serve"], stdin=conn.fileno(),
                       stdout=conn.fileno(), stderr=err)
        conn.close()
