/*
 * DriveSetup passes B_FORCE_UNMOUNT to BPartition::Unmount. Linux
 * MNT_FORCE has the same value.
 */
#ifndef _FS_VOLUME_H
#define _FS_VOLUME_H

#include <SupportDefs.h>

#define B_FORCE_UNMOUNT 1

#endif
