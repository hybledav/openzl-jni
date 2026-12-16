package io.github.hybledav;

/** An SDDL compiler diagnostic. The exception message includes the source excerpt when available. */
public final class OpenZLSddlException extends IllegalArgumentException {
    private static final long serialVersionUID = 1L;

    private final String sourceName;
    private final String location;

    OpenZLSddlException(String message, String sourceName, String location) {
        super(message);
        this.sourceName = sourceName;
        this.location = location;
    }

    /** The label supplied to the compiler, or {@code <jni>} by default. */
    public String sourceName() {
        return sourceName;
    }

    /** The compiler's one-based source range, such as {@code records.sddl:2:4-7}, or an empty string. */
    public String location() {
        return location;
    }
}
