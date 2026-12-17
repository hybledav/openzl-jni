package io.github.hybledav.utils.sao;

/**
 * Row-oriented benchmark representation of a star in the SAO catalog.
 * The Silesia file has no separate catalog ID, HD, DM or GC fields.
 */
public final class SaoStarRecord {
    public final int catalogId;
    public final int saoNumber;
    /** Right ascension in milliarcseconds. */
    public final int raRaw;
    /** Declination in milliarcseconds. */
    public final int decRaw;
    public final byte spectral0;
    public final byte spectral1;
    public final int magnitudeFloatBits;
    /** Raw float bits for right ascension proper motion in radians per year. */
    public final int raPmFloatBits;
    /** Raw float bits for declination proper motion in radians per year. */
    public final int decPmFloatBits;
    public final int hd;
    public final int dm;
    public final int gc;

    public SaoStarRecord(int catalogId,
                         int saoNumber,
                         int raRaw,
                         int decRaw,
                         byte spectral0,
                         byte spectral1,
                         int magnitudeFloatBits,
                         int raPmFloatBits,
                         int decPmFloatBits,
                         int hd,
                         int dm,
                         int gc) {
        this.catalogId = catalogId;
        this.saoNumber = saoNumber;
        this.raRaw = raRaw;
        this.decRaw = decRaw;
        this.spectral0 = spectral0;
        this.spectral1 = spectral1;
        this.magnitudeFloatBits = magnitudeFloatBits;
        this.raPmFloatBits = raPmFloatBits;
        this.decPmFloatBits = decPmFloatBits;
        this.hd = hd;
        this.dm = dm;
        this.gc = gc;
    }
}
