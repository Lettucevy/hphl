import java.util.stream.IntStream;

public class ParallelBenchmark {
    public static void main(String[] args) {
        if (args.length == 0) {
            System.out.println("Usage: ParallelBenchmark <par_mandelbrot|par_raytracer>");
            return;
        }
        switch (args[0].toLowerCase()) {
            case "par_mandelbrot": runParallelMandelbrot(); break;
            case "par_raytracer":  runParallelRaytracer();  break;
            case "par_channel":    runParallelChannel();    break;
            default: System.out.println("Unknown: " + args[0]); break;
        }
    }

    static void runParallelMandelbrot() {
        int width = 1200, height = 1200, maxIter = 200;
        double x0 = -2.0, x1 = 0.5, y0 = -1.25, y1 = 1.25;
        double dx = (x1 - x0) / width;
        double dy = (y1 - y0) / height;
        long t0 = System.nanoTime();
        long totalIter = IntStream.range(0, height).parallel().mapToLong(py -> {
            double ci = y0 + py * dy;
            long rowIter = 0;
            for (int px = 0; px < width; px++) {
                double cr = x0 + px * dx;
                double zr = 0.0, zi = 0.0;
                int iter = 0;
                while (iter < maxIter) {
                    double zr2 = zr * zr;
                    double zi2 = zi * zi;
                    if (zr2 + zi2 > 4.0) break;
                    double newZi = 2.0 * zr * zi + ci;
                    zr = zr2 - zi2 + cr;
                    zi = newZi;
                    iter++;
                }
                rowIter += iter;
            }
            return rowIter;
        }).sum();
        long ms = (System.nanoTime() - t0) / 1_000_000;
        System.out.println("Checksum: " + totalIter);
        System.out.println("Time: " + ms + " ms");
    }

    static void runParallelRaytracer() {
        int width = 800, height = 800;
        double[] s1c = {0,0,-5}, s2c = {2,0.5,-6}, s3c = {-2,-0.5,-4.5};
        double s1r = 1.0, s2r = 1.2, s3r = 0.8;
        double[] light = normalize(5, 10, -2);
        double[] rowSums = new double[height];
        long t0 = System.nanoTime();
        IntStream.range(0, height).parallel().forEach(y -> {
            double vy = (y*2.0 - height) / (height*1.0);
            double rowI = 0;
            for (int x = 0; x < width; x++) {
                double vx = (x*2.0 - width) / (width*1.0);
                double[] rd = normalize(vx, -vy, -1.0);
                double t1 = hit(s1c, s1r, new double[]{0,0,0}, rd);
                double t2 = hit(s2c, s2r, new double[]{0,0,0}, rd);
                double t3 = hit(s3c, s3r, new double[]{0,0,0}, rd);
                double minT = 999999.0;
                double[] center = null;
                if (t1 > 0 && t1 < minT) { minT = t1; center = s1c; }
                if (t2 > 0 && t2 < minT) { minT = t2; center = s2c; }
                if (t3 > 0 && t3 < minT) { minT = t3; center = s3c; }
                if (center != null) {
                    double hx = rd[0]*minT, hy = rd[1]*minT, hz = rd[2]*minT;
                    double[] normal = normalize(hx - center[0], hy - center[1], hz - center[2]);
                    double diff = normal[0]*light[0] + normal[1]*light[1] + normal[2]*light[2];
                    if (diff < 0) diff = 0;
                    rowI += diff + 0.1;
                }
            }
            rowSums[y] = rowI;
        });
        double totalIntensity = 0;
        for (double s : rowSums) totalIntensity += s;
        long ms = (System.nanoTime() - t0) / 1_000_000;
        System.out.println("Checksum: " + totalIntensity);
        System.out.println("Time: " + ms + " ms");
    }

    static double hit(double[] center, double radius, double[] ro, double[] rd) {
        double ocx = ro[0] - center[0], ocy = ro[1] - center[1], ocz = ro[2] - center[2];
        double a = rd[0]*rd[0] + rd[1]*rd[1] + rd[2]*rd[2];
        double b = 2.0 * (ocx*rd[0] + ocy*rd[1] + ocz*rd[2]);
        double c = ocx*ocx + ocy*ocy + ocz*ocz - radius*radius;
        double disc = b*b - 4*a*c;
        if (disc < 0) return -1;
        double sq = Math.sqrt(disc);
        double t = (-b - sq) / (2*a);
        if (t > 0.001) return t;
        t = (-b + sq) / (2*a);
        if (t > 0.001) return t;
        return -1;
    }

    static double[] normalize(double x, double y, double z) {
        double d = Math.sqrt(x*x + y*y + z*z);
        if (d <= 0) return new double[]{x, y, z};
        return new double[]{x/d, y/d, z/d};
    }

    static void runParallelChannel() {
        int n = 1000000;
        java.util.concurrent.ArrayBlockingQueue<Integer> ch = new java.util.concurrent.ArrayBlockingQueue<>(1024);
        int[] total = new int[1];
        long t0 = System.nanoTime();

        Thread prod = Thread.ofPlatform().start(() -> {
            try {
                for (int i = 1; i <= n; i++) {
                    ch.put(i);
                }
                ch.put(-1);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        });

        Thread cons = Thread.ofPlatform().start(() -> {
            try {
                int s = 0;
                int x = ch.take();
                while (x != -1) {
                    s += (x & 1);
                    x = ch.take();
                }
                total[0] = s;
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        });

        try {
            prod.join();
            cons.join();
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }

        long ms = (System.nanoTime() - t0) / 1_000_000;
        System.out.println("Checksum: " + total[0]);
        System.out.println("Time: " + ms + " ms");
    }
}
