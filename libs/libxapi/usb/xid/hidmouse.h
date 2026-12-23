/*
 * Copyright (c) 2026 - Team Resurgent.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Minimal HID report-descriptor walk for a USB mouse. It answers one question:
 * does the mouse's own (report protocol) input report put X and Y where a boot
 * mouse report has them (byte 1 and byte 2, 8 bits each, no report ID)?
 *
 * The XDK's mouse driver, and RXDK's before XID_MouseOpen always selected boot
 * protocol, left a mouse in report protocol unless its GET_REPORT answer was
 * longer than 4 bytes. A mouse left there is read correctly only if its report
 * format matches the boot format, which is what this checks.
 *
 * No Xbox headers: the same code is built and tested on the host.
 */
#ifndef XID_HIDMOUSE_H
#define XID_HIDMOUSE_H

typedef struct _HID_MOUSE_LAYOUT
{
    unsigned char ReportIds;     /* 1 if the descriptor declares report IDs */
    unsigned char XBit;          /* bit offset of X in the input report, 0xFF if not found */
    unsigned char XSize;         /* bits, 0 if not found */
    unsigned char YBit;
    unsigned char YSize;
} HID_MOUSE_LAYOUT;

/* 1 if the mouse's report format reads correctly as a boot report, else 0. */
static int HidMouseLayoutIsBoot(const HID_MOUSE_LAYOUT *Layout)
{
    return !Layout->ReportIds &&
           8 == Layout->XBit && 8 == Layout->XSize &&
           16 == Layout->YBit && 8 == Layout->YSize;
}

/*
 * Walk Descriptor and fill Layout from the first input report. Returns 1 if X
 * and Y were found, else 0 (Layout then holds what was found).
 */
static int HidMouseParseDescriptor(const unsigned char *Descriptor, unsigned Length,
                                   HID_MOUSE_LAYOUT *Layout)
{
    /* Global state, with a small Push/Pop stack. */
    unsigned usagePage = 0, reportSize = 0, reportCount = 0;
    unsigned stackPage[4], stackSize[4], stackCount[4];
    unsigned stackDepth = 0;
    /* Local state, cleared after each main item. */
    unsigned usages[16];
    unsigned usageCount = 0, usageMin = 0, usageMax = 0, haveRange = 0;
    unsigned bitOffset = 0;
    unsigned i = 0;

    Layout->ReportIds = 0;
    Layout->XBit = 0xFF;
    Layout->XSize = 0;
    Layout->YBit = 0xFF;
    Layout->YSize = 0;

    while (i < Length)
    {
        unsigned char prefix = Descriptor[i];
        unsigned size, type, tag, value = 0, k;

        if (0xFE == prefix)                       /* long item: skip it */
        {
            if (i + 1 >= Length)
                break;
            i += 3 + Descriptor[i + 1];
            continue;
        }
        size = prefix & 3;
        if (3 == size)
            size = 4;
        type = (prefix >> 2) & 3;
        tag = prefix >> 4;
        if (i + 1 + size > Length)
            break;
        for (k = 0; k < size; k++)
            value |= (unsigned)Descriptor[i + 1 + k] << (8 * k);
        i += 1 + size;

        if (1 == type)                            /* global */
        {
            switch (tag)
            {
            case 0x0: usagePage = value; break;
            case 0x7: reportSize = value; break;
            case 0x8: Layout->ReportIds = 1; break;
            case 0x9: reportCount = value; break;
            case 0xA:                             /* push */
                if (stackDepth < 4)
                {
                    stackPage[stackDepth] = usagePage;
                    stackSize[stackDepth] = reportSize;
                    stackCount[stackDepth] = reportCount;
                    stackDepth++;
                }
                break;
            case 0xB:                             /* pop */
                if (stackDepth > 0)
                {
                    stackDepth--;
                    usagePage = stackPage[stackDepth];
                    reportSize = stackSize[stackDepth];
                    reportCount = stackCount[stackDepth];
                }
                break;
            }
        }
        else if (2 == type)                       /* local */
        {
            /* A 4-byte usage carries its own page in the high 16 bits. */
            unsigned full = (4 == size) ? value : ((usagePage << 16) | value);
            switch (tag)
            {
            case 0x0:
                if (usageCount < 16)
                    usages[usageCount++] = full;
                break;
            case 0x1: usageMin = full; haveRange = 1; break;
            case 0x2: usageMax = full; haveRange = 1; break;
            }
        }
        else if (0 == type)                       /* main */
        {
            if (0x8 == tag)                       /* Input */
            {
                /* Constant fields are padding; they still take up bits. */
                if (!(value & 1))
                {
                    for (k = 0; k < reportCount; k++)
                    {
                        unsigned usage;
                        unsigned bit = bitOffset + k * reportSize;
                        if (usageCount)
                            usage = usages[k < usageCount ? k : usageCount - 1];
                        else if (haveRange && usageMin + k <= usageMax)
                            usage = usageMin + k;
                        else
                            continue;
                        if (0x00010030 == usage && 0xFF == Layout->XBit && bit < 0xFF)
                        {
                            Layout->XBit = (unsigned char)bit;
                            Layout->XSize = (unsigned char)reportSize;
                        }
                        else if (0x00010031 == usage && 0xFF == Layout->YBit && bit < 0xFF)
                        {
                            Layout->YBit = (unsigned char)bit;
                            Layout->YSize = (unsigned char)reportSize;
                        }
                    }
                }
                bitOffset += reportSize * reportCount;
            }
            usageCount = 0;
            usageMin = usageMax = haveRange = 0;
        }
    }
    return 0xFF != Layout->XBit && 0xFF != Layout->YBit;
}

#endif /* XID_HIDMOUSE_H */
