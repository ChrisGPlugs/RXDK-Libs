/*
 * Copyright (c) 2026 - Team Resurgent.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * Minimal HID report-descriptor walk for a USB mouse. It finds where the
 * buttons, X, Y and wheel sit in the mouse's own (report protocol) input
 * report, so that:
 *
 *  - XID_MouseOpen can tell whether the XDK's driver would have read the mouse.
 *    That driver left a mouse in report protocol unless its GET_REPORT answer
 *    was longer than 4 bytes, and a mouse left there is read correctly only if
 *    its report format matches the boot format (HidMouseLayoutIsBoot).
 *
 *  - The driver can read a wheel mouse in its own format. The boot format has
 *    only buttons, X and Y; many mice drop the wheel byte in boot protocol.
 *    HidMouseDecode turns a report into the boot-style four bytes.
 *
 * No Xbox headers: the same code is built and tested on the host.
 */
#ifndef XID_HIDMOUSE_H
#define XID_HIDMOUSE_H

typedef struct _HID_MOUSE_LAYOUT
{
    unsigned char ReportIds;     /* 1 if the descriptor declares report IDs */
    unsigned char ReportId;      /* the report that holds X (0 without IDs) */
    unsigned char XBit;          /* bit offset in that report after its ID byte, 0xFF if not found */
    unsigned char XSize;         /* bits, 0 if not found */
    unsigned char YBit;
    unsigned char YSize;
    unsigned char WheelBit;      /* 0xFF if the mouse has no wheel */
    unsigned char WheelSize;
    unsigned char ButtonBit;     /* bit of button 1, 0xFF if not found */
    unsigned char ButtonCount;   /* consecutive 1-bit buttons from ButtonBit (max 5 used) */
    unsigned char ReportBytes;   /* length of that report, ID byte included */
} HID_MOUSE_LAYOUT;

/* 1 if the mouse's report format reads correctly as a boot report, else 0. */
static int HidMouseLayoutIsBoot(const HID_MOUSE_LAYOUT *Layout)
{
    return !Layout->ReportIds &&
           8 == Layout->XBit && 8 == Layout->XSize &&
           16 == Layout->YBit && 8 == Layout->YSize;
}

/*
 * 1 if HidMouseDecode can read this layout from reports of at most MaxBytes:
 * X and Y found, fields of 2 to 16 bits, all inside the report.
 */
static int HidMouseLayoutIsDecodable(const HID_MOUSE_LAYOUT *Layout, unsigned MaxBytes)
{
    if (0xFF == Layout->XBit || 0xFF == Layout->YBit)
        return 0;
    if (Layout->XSize < 2 || Layout->XSize > 16 || Layout->YSize < 2 || Layout->YSize > 16)
        return 0;
    if (0xFF != Layout->WheelBit && (Layout->WheelSize < 2 || Layout->WheelSize > 16))
        return 0;
    return 0 != Layout->ReportBytes && Layout->ReportBytes <= MaxBytes;
}

/* Signed field of Size bits at Bit (HID bit order); 0 if past Length bytes. */
static int HidMouseField(const unsigned char *Data, unsigned Length, unsigned Bit, unsigned Size)
{
    unsigned value = 0, i;
    if ((Bit + Size + 7) / 8 > Length)
        return 0;
    for (i = 0; i < Size; i++)
        if (Data[(Bit + i) / 8] & (1u << ((Bit + i) % 8)))
            value |= 1u << i;
    if (value & (1u << (Size - 1)))              /* sign-extend */
        return (int)value - (int)(1u << Size);
    return (int)value;
}

static signed char HidMouseClamp(int v)
{
    return (signed char)(v < -128 ? -128 : v > 127 ? 127 : v);
}

/*
 * Decode one input report into boot-style bytes: Out[0] buttons (bit 0 = button 1),
 * Out[1] X, Out[2] Y, Out[3] wheel, each clamped to -128..127. Returns 0 if the
 * report is another report ID (not the mouse report), else 1.
 */
static int HidMouseDecode(const HID_MOUSE_LAYOUT *Layout, const unsigned char *Report,
                          unsigned Length, unsigned char Out[4])
{
    unsigned i, count;
    unsigned char buttons = 0;

    if (Layout->ReportIds)
    {
        if (0 == Length || Report[0] != Layout->ReportId)
            return 0;
        Report++;
        Length--;
    }
    if (0xFF != Layout->ButtonBit)
    {
        count = Layout->ButtonCount > 5 ? 5 : Layout->ButtonCount;
        for (i = 0; i < count; i++)
        {
            unsigned bit = Layout->ButtonBit + i;
            if (bit / 8 < Length && (Report[bit / 8] & (1u << (bit % 8))))
                buttons |= (unsigned char)(1u << i);
        }
    }
    Out[0] = buttons;
    Out[1] = (unsigned char)HidMouseClamp(HidMouseField(Report, Length, Layout->XBit, Layout->XSize));
    Out[2] = (unsigned char)HidMouseClamp(HidMouseField(Report, Length, Layout->YBit, Layout->YSize));
    Out[3] = 0xFF == Layout->WheelBit ? 0 :
             (unsigned char)HidMouseClamp(HidMouseField(Report, Length, Layout->WheelBit, Layout->WheelSize));
    return 1;
}

/*
 * Walk Descriptor and fill Layout for the input report that holds X. Returns 1
 * if X and Y were found, else 0 (Layout then holds what was found).
 */
static int HidMouseParseDescriptor(const unsigned char *Descriptor, unsigned Length,
                                   HID_MOUSE_LAYOUT *Layout)
{
    /* Global state, with a small Push/Pop stack. */
    unsigned usagePage = 0, reportSize = 0, reportCount = 0, reportId = 0;
    unsigned stackPage[4], stackSize[4], stackCount[4], stackId[4];
    unsigned stackDepth = 0;
    /* Local state, cleared after each main item. */
    unsigned usages[16];
    unsigned usageCount = 0, usageMin = 0, usageMax = 0, haveRange = 0;
    /* Input bits used so far, per report ID (IDs 0..15; others share slot 15). */
    unsigned bitOffset[16] = {0};
    unsigned i = 0, xReport = 0, buttonReport = 0;

    Layout->ReportIds = 0;
    Layout->ReportId = 0;
    Layout->XBit = 0xFF;
    Layout->XSize = 0;
    Layout->YBit = 0xFF;
    Layout->YSize = 0;
    Layout->WheelBit = 0xFF;
    Layout->WheelSize = 0;
    Layout->ButtonBit = 0xFF;
    Layout->ButtonCount = 0;
    Layout->ReportBytes = 0;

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
            case 0x8: Layout->ReportIds = 1; reportId = value; break;
            case 0x9: reportCount = value; break;
            case 0xA:                             /* push */
                if (stackDepth < 4)
                {
                    stackPage[stackDepth] = usagePage;
                    stackSize[stackDepth] = reportSize;
                    stackCount[stackDepth] = reportCount;
                    stackId[stackDepth] = reportId;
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
                    reportId = stackId[stackDepth];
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
                unsigned slot = reportId < 16 ? reportId : 15;
                /* The fields below belong to the mouse report once X is found in it. */
                int mine = (0xFF == Layout->XBit) || (reportId == xReport);
                /* Constant fields are padding; they still take up bits. */
                if (!(value & 1))
                {
                    for (k = 0; k < reportCount; k++)
                    {
                        unsigned usage;
                        unsigned bit = bitOffset[slot] + k * reportSize;
                        if (usageCount)
                            usage = usages[k < usageCount ? k : usageCount - 1];
                        else if (haveRange && usageMin + k <= usageMax)
                            usage = usageMin + k;
                        else
                            continue;
                        if (bit >= 0xFF)
                            continue;
                        if (0x00010030 == usage && 0xFF == Layout->XBit)
                        {
                            Layout->XBit = (unsigned char)bit;
                            Layout->XSize = (unsigned char)reportSize;
                            xReport = reportId;
                            Layout->ReportId = (unsigned char)reportId;
                            mine = 1;
                            if (0xFF != Layout->ButtonBit && buttonReport != reportId)
                            {
                                Layout->ButtonBit = 0xFF;   /* buttons of another report */
                                Layout->ButtonCount = 0;
                            }
                        }
                        else if (!mine)
                        {
                            continue;
                        }
                        else if (0x00010031 == usage && 0xFF == Layout->YBit)
                        {
                            Layout->YBit = (unsigned char)bit;
                            Layout->YSize = (unsigned char)reportSize;
                        }
                        else if (0x00010038 == usage && 0xFF == Layout->WheelBit)
                        {
                            Layout->WheelBit = (unsigned char)bit;
                            Layout->WheelSize = (unsigned char)reportSize;
                        }
                        else if (0x00090001 == usage && 1 == reportSize &&
                                 (0xFF == Layout->ButtonBit || 0xFF == Layout->XBit))
                        {
                            Layout->ButtonBit = (unsigned char)bit;
                            Layout->ButtonCount = 1;
                            buttonReport = reportId;
                        }
                        else if ((usage >> 16) == 0x0009 && 1 == reportSize &&
                                 0xFF != Layout->ButtonBit &&
                                 bit == (unsigned)Layout->ButtonBit + Layout->ButtonCount &&
                                 (usage & 0xFFFF) == (unsigned)Layout->ButtonCount + 1)
                        {
                            Layout->ButtonCount++;
                        }
                    }
                }
                bitOffset[slot] += reportSize * reportCount;
            }
            usageCount = 0;
            usageMin = usageMax = haveRange = 0;
        }
    }

    if (0xFF != Layout->XBit)
    {
        unsigned slot = xReport < 16 ? xReport : 15;
        unsigned bytes = (bitOffset[slot] + 7) / 8 + (Layout->ReportIds ? 1 : 0);
        Layout->ReportBytes = (unsigned char)(bytes > 0xFF ? 0xFF : bytes);
    }
    return 0xFF != Layout->XBit && 0xFF != Layout->YBit;
}

#endif /* XID_HIDMOUSE_H */
