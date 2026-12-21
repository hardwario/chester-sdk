#
# Copyright (c) 2026 HARDWARIO a.s.
#
# SPDX-License-Identifier: LicenseRef-HARDWARIO-5-Clause
#

zephyr_library()

zephyr_library_sources(ctr_x16.c)
zephyr_library_sources_ifdef(CONFIG_CTR_X16_SHELL ctr_x16_shell.c)
