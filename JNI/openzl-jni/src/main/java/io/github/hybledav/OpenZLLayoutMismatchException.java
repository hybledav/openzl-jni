package io.github.hybledav;

/** A decoded frame does not have the stream layout expected by the requested protobuf decoder. */
public final class OpenZLLayoutMismatchException extends IllegalStateException {
    private static final long serialVersionUID = 1L;

    public OpenZLLayoutMismatchException(String message) {
        super(message);
    }
}
