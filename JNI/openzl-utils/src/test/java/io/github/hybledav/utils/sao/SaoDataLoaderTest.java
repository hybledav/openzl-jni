package io.github.hybledav.utils.sao;

import org.junit.jupiter.api.Test;

import java.util.Base64;

import static org.junit.jupiter.api.Assertions.assertEquals;

class SaoDataLoaderTest {
    @Test
    void parsesSequentialStarNumbersAndPhysicalFields() {
        // The first and last Silesia SAO rows under a two-entry header starting at 41.
        byte[] catalog = Base64.getDecoder().decode(
                "KAAAACkAAAACAAAAAAAAAAEAAAABAAAAHAAAANSnuwu3Sjg/a6YV2sAX9z9BMNAC"
                        + "mQYitaqUJjJG5/RI9BwZQOnsoAHaZve/SzB6Az9nuzP/3nmz");

        var records = SaoDataLoader.parseCatalog(catalog);

        assertEquals(2, records.size());
        var first = records.get(0);
        assertEquals(41, first.saoNumber);
        assertEquals(0, first.catalogId);
        assertEquals(76_455, first.raRaw);
        assertEquals(297_701_820, first.decRaw);
        assertEquals((byte) 'A', first.spectral0);
        assertEquals((byte) '0', first.spectral1);
        assertEquals(7.2f, Float.intBitsToFloat(first.magnitudeFloatBits));
        assertEquals(0xb5220699, first.raPmFloatBits);
        assertEquals(0x322694aa, first.decPmFloatBits);

        var last = records.get(1);
        assertEquals(42, last.saoNumber);
        assertEquals(1_294_987_305, last.raRaw);
        assertEquals(-301_685_020, last.decRaw);
        assertEquals((byte) 'K', last.spectral0);
        assertEquals((byte) '0', last.spectral1);
        assertEquals(8.9f, Float.intBitsToFloat(last.magnitudeFloatBits));
        assertEquals(0x33bb673f, last.raPmFloatBits);
        assertEquals(0xb379deff, last.decPmFloatBits);
    }
}
