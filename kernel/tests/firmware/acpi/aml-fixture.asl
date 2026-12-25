/*
 * Controlled AML fixture for the ACPICA input interpreter self test.
 * Keep this as one DSDT per file and regenerate the C fixture with
 * utils/regen-acpi-fixture.sh.
 */
DefinitionBlock ("aml-fixture.aml", "DSDT", 2, "AUXOS ", "ACPITEST", 1)
{
    Mutex (MTX0, 0)
    OperationRegion (RAM0, SystemMemory, 0x10000000, 0x10)
    Field (RAM0, ByteAcc, NoLock, Preserve)
    {
        TEST, 8
    }

    Device (TST0)
    {
        Name (_HID, "AUX0001")
        Name (_CID, Package () { "AUX0002" })
        Name (_UID, 42)
        Name (INCT, 0)
        Method (_DSD, 0, NotSerialized)
        {
            Return (Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package ()
                {
                    Package () { "test-u32", 0x12345678 },
                    Package () { "test-array", Package () { 1, 2, 3 } },
                    Package () { "test-string", "auxos-property" },
                    Package () { "test-reference", \TST0 }
                }
            })
        }

        Method (_STA, 0, NotSerialized)
        {
            Return (0x0F)
        }

        Method (_INI, 0, NotSerialized)
        {
            INCT++
        }

        Method (VAL0, 0, NotSerialized)
        {
            Return (0x1234)
        }

        Method (STR0, 0, NotSerialized)
        {
            Return ("auxos")
        }

        Method (VALU, 0, NotSerialized)
        {
            Return (TEST)
        }

        Method (MUTX, 0, NotSerialized)
        {
            Acquire (MTX0, 1000)
            Release (MTX0)
            Return (0x55)
        }

        Method (SLP0, 0, NotSerialized)
        {
            Stall (10)
            Return (0x66)
        }

        Method (BADT, 0, NotSerialized)
        {
            Return (Package (1) { 1 })
        }

        Method (_CRS, 0, NotSerialized)
        {
            Return (ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x20000000, 0x1000)
                IO (Decode16, 0x0100, 0x0100, 0x01, 0x08)
                IRQ (Level, ActiveLow, Shared) { 5 }
            })
        }
    }

    Device (TST1)
    {
        Name (_HID, "AUX0011")
        Method (_STA, 0, NotSerialized) { Return (0) }
    }

    Device (TST2)
    {
        Name (_HID, "AUX0012")
        Method (_STA, 0, NotSerialized)
        {
            Return (DerefOf (Index (Package () { Package () { 0x0f } }, 0)))
        }
    }

    Device (TST3)
    {
        Name (_HID, "AUX0013")
        Method (_CRS, 0, NotSerialized)
        {
            Return (Buffer (One) { 0x00 })
        }
    }

    Device (TST4)
    {
        Name (_HID, "PRP0001")
        Method (_DSD, 0, NotSerialized)
        {
            Return (Package ()
            {
                ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
                Package () { Package () { "compatible", "ns16550a" } }
            })
        }
        Method (_CRS, 0, NotSerialized)
        {
            Return (ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x21000000, 0x1000)
            })
        }
    }

    Device (TST5)
    {
        Name (_HID, "AUX0015")
        Name (_UID, "dependency-user")
        Name (_DEP, Package () { \TST0 })
    }

    Device (LNK0)
    {
        Name (_HID, "AUX0017")
        Name (_CRS, ResourceTemplate ()
        {
            Interrupt (ResourceConsumer, Level, ActiveLow, Shared) { 41, 42 }
        })
    }

    Device (LNK1)
    {
        Name (_HID, "AUX0018")
        Name (_CRS, ResourceTemplate ()
        {
            Memory32Fixed (ReadWrite, 0x22000000, 0x1000)
        })
    }

    Device (TST6)
    {
        Name (_HID, "AUX0016")
        Name (_PRT, Package ()
        {
            Package () { 0x0001FFFF, 0, Zero, 40 },
            Package () { 0x0001FFFF, 1, \LNK0, 0 },
            Package () { 0x0001FFFF, 2, \LNK0, 1 },
            Package () { 0x0001FFFF, 3, \LNK0, 2 },
            Package () { 0x0002FFFF, 0, \LNK1, 0 }
        })
    }
}
