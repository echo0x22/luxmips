#!/bin/sh
# Loader name/version for the menu (luxmenu sys.c reads /etc/luxmips/loader). OmniBoot
# 2611171200+ writes VFBOOT:/vf320.loader at every boot; vf-boot copies it when it changed.
[ -x /usr/local/bin/vf-boot ] && /usr/local/bin/vf-boot loader >/dev/null 2>&1
exit 0
