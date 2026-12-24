package io.github.bearfeet0511.stadiumrecomp;

import java.io.*;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.zip.GZIPInputStream;

// GLideN64 gzip cache with legacy 29-byte records, RGBA8 and Rice keys.
// Keep the original decompressed layout so RT64 can seek directly to each image.
final class HtcImport {
    static final String FILE = "stadium.htc.raw";

    static int install(InputStream source, File dir) throws IOException {
        File temp = File.createTempFile("htc-", ".tmp", dir);
        try {
            int count = 0;
            try (DataInputStream in = new DataInputStream(new BufferedInputStream(
                         new GZIPInputStream(source, 65536), 65536));
                 OutputStream out = new BufferedOutputStream(new FileOutputStream(temp))) {
                byte[] header = new byte[29], buffer = new byte[65536];
                ByteBuffer fields = ByteBuffer.wrap(header).order(ByteOrder.LITTLE_ENDIAN);
                in.readFully(header, 0, 4);
                if (fields.getInt(0) != 0x40020000) throw new IOException("Unsupported HTC header");
                out.write(header, 0, 4);
                long total = 4;
                for (int first; (first = in.read()) != -1;) {
                    header[0] = (byte) first;
                    in.readFully(header, 1, 28);
                    int w = fields.getInt(8), h = fields.getInt(12), size = fields.getInt(25);
                    if (fields.getInt(4) != 0 || w < 1 || h < 1 || w > 4096 || h > 4096 ||
                            fields.getInt(16) != 0x8058 || fields.getInt(20) != 0x14011908 ||
                            header[24] != 1 || size != w*h*4 || size > 16777216)
                        throw new IOException("Unsupported HTC texture #" + (count + 1));
                    total += size + 29;
                    if (++count > 65536 || total > 1073741824L) throw new IOException("HTC too large");
                    out.write(header);
                    while (size > 0) {
                        int n = Math.min(buffer.length, size);
                        in.readFully(buffer, 0, n);
                        out.write(buffer, 0, n);
                        size -= n;
                    }
                }
                if (count == 0) throw new IOException("Empty HTC");
            }
            if (!temp.renameTo(new File(dir, FILE))) throw new IOException("HTC install failed");
            return count;
        } finally {
            temp.delete();
        }
    }
}
