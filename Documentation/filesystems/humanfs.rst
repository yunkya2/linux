=======
humanfs
=======

humanfs exposes filesystems managed by the resident Human68k DOS to Linux on
the X68000.  It is a nodev filesystem and is mounted with::

    mkdir -p /mnt
    mount -t humanfs none /mnt

The mount root contains one lower-case directory per available Human68k drive.
For example, ``/mnt/c/foo.txt`` accesses ``C:\\FOO.TXT`` through Human68k DOS
calls.

The filesystem supports directory enumeration, lookup, regular file I/O,
creation, truncation, deletion, directory creation/removal, and rename.  DOS
calls are serialized because Human68k file searches and handles are not
reentrant.

Human68k has no Unix ownership, permission, hard-link, or symbolic-link model.
humanfs therefore presents all objects as owned by root, maps the DOS read-only
attribute to Linux write permission, and does not implement links.  Names are
passed to Human68k unchanged; userspace is responsible for using the filename
encoding understood by the installed Human68k environment.
