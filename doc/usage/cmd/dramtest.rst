.. SPDX-License-Identifier: GPL-2.0+

dramtest command
===============

Synopsis
--------

::

    dramtest [iterations]

Description
-----------

The *dramtest* command runs the *mtest* command over usable ranges in each
detected DRAM bank. It excludes the relocated U-Boot image, the control device
tree, all FDT memory-reservation entries, and all enabled fixed ranges listed
by ``reg`` in ``/reserved-memory``. It also excludes the top of the bank
containing U-Boot's stack, leaving a 1 MiB guard below the saved stack limit.

The command requires a valid control device tree. If an enabled
``/reserved-memory`` child has a dynamic ``size`` reservation without a
fixed ``reg`` address, the command stops rather than risking writes to an
unknown reserved area. Each tested range is destructive: the original data
is not restored.

Progress is printed between safe ranges, including elapsed time and estimated
remaining time. The *mtest* command reports progress during its longer memory
passes.

iterations
	number of full passes. Defaults to one. Use zero to repeat until
	interrupted with CTRL+C.

Examples
--------

::

    => dramtest
    => dramtest 10
    => dramtest 0

Configuration
-------------

Enable ``CONFIG_CMD_DRAMTEST`` together with ``CONFIG_CMD_MEMTEST`` and
``CONFIG_OF_CONTROL``.
