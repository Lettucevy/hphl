using System;
using System.Diagnostics;
using System.Threading;
using System.Threading.Tasks;

namespace DefinitiveBenchmark
{
    class ParallelBenchmark
    {
        static void Main(string[] args)
        {
            if (args.Length == 0)
            {
                Console.WriteLine("Usage: ParallelBenchmark <par_mandelbrot|par_raytracer>");
                return;
            }
            switch (args[0].ToLower())
            {
                case "par_mandelbrot": RunParallelMandelbrot(); break;
                case "par_raytracer":  RunParallelRaytracer();  break;
                case "par_channel":    RunParallelChannel();    break;
                default: Console.WriteLine("Unknown: " + args[0]); break;
            }
        }

        static void RunParallelMandelbrot()
        {
            int width = 1200;
            int height = 1200;
            int maxIter = 200;
            double x0 = -2.0, x1 = 0.5, y0 = -1.25, y1 = 1.25;
            double dx = (x1 - x0) / (width * 1.0);
            double dy = (y1 - y0) / (height * 1.0);
            long totalIter = 0;
            var sw = Stopwatch.StartNew();
            Parallel.For(0, height, () => 0L, (py, state, localSum) =>
            {
                double ci = y0 + py * dy;
                long rowIter = 0;
                for (int px = 0; px < width; px++)
                {
                    double cr = x0 + px * dx;
                    double zr = 0.0, zi = 0.0;
                    int iter = 0;
                    while (iter < maxIter)
                    {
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
                return localSum + rowIter;
            }, localSum => Interlocked.Add(ref totalIter, localSum));
            sw.Stop();
            Console.WriteLine($"Checksum: {totalIter}");
            Console.WriteLine($"Time: {sw.ElapsedMilliseconds} ms");
        }

        struct Vec3
        {
            public double x, y, z;
            public Vec3(double x, double y, double z) { this.x = x; this.y = y; this.z = z; }
            public double Dot(in Vec3 o) => x*o.x + y*o.y + z*o.z;
            public Vec3 Add(in Vec3 o) => new Vec3(x+o.x, y+o.y, z+o.z);
            public Vec3 Sub(in Vec3 o) => new Vec3(x-o.x, y-o.y, z-o.z);
            public Vec3 Mul(double s) => new Vec3(x*s, y*s, z*s);
            public Vec3 Norm()
            {
                double d = Dot(this);
                double l = Math.Sqrt(d);
                if (l <= 0.0) return this;
                return new Vec3(x/l, y/l, z/l);
            }
        }

        struct Sphere
        {
            public Vec3 center;
            public double radius;
            public Sphere(Vec3 c, double r) { center = c; radius = r; }
            public double Hit(in Vec3 ro, in Vec3 rd)
            {
                Vec3 oc = ro.Sub(center);
                double a = rd.Dot(rd);
                double b = 2.0 * oc.Dot(rd);
                double c = oc.Dot(oc) - radius * radius;
                double disc = b*b - 4.0*a*c;
                if (disc < 0.0) return -1.0;
                double sq = Math.Sqrt(disc);
                double t = (-b - sq) / (2.0*a);
                if (t > 0.001) return t;
                t = (-b + sq) / (2.0*a);
                if (t > 0.001) return t;
                return -1.0;
            }
        }

        static void RunParallelRaytracer()
        {
            int width = 800, height = 800;
            Sphere s1 = new Sphere(new Vec3(0,0,-5), 1.0);
            Sphere s2 = new Sphere(new Vec3(2,0.5,-6), 1.2);
            Sphere s3 = new Sphere(new Vec3(-2,-0.5,-4.5), 0.8);
            Vec3 light = new Vec3(5,10,-2).Norm();
            Vec3 ro = new Vec3(0,0,0);
            double totalIntensity = 0.0;
            var sw = Stopwatch.StartNew();
            Parallel.For(0, height, () => 0.0, (y, state, localSum) =>
            {
                double vy = (y*2.0 - height) / (height*1.0);
                double rowI = 0.0;
                for (int x = 0; x < width; x++)
                {
                    double vx = (x*2.0 - width) / (width*1.0);
                    Vec3 rd = new Vec3(vx, -vy, -1.0).Norm();
                    double t1 = s1.Hit(ro, rd);
                    double t2 = s2.Hit(ro, rd);
                    double t3 = s3.Hit(ro, rd);
                    double minT = 999999.0;
                    int hitIdx = 0;
                    if (t1 > 0 && t1 < minT) { minT = t1; hitIdx = 1; }
                    if (t2 > 0 && t2 < minT) { minT = t2; hitIdx = 2; }
                    if (t3 > 0 && t3 < minT) { minT = t3; hitIdx = 3; }
                    if (hitIdx > 0)
                    {
                        Vec3 center = hitIdx == 1 ? s1.center : hitIdx == 2 ? s2.center : s3.center;
                        Vec3 hitPoint = ro.Add(rd.Mul(minT));
                        Vec3 normal = hitPoint.Sub(center).Norm();
                        double diff = normal.Dot(light);
                        if (diff < 0) diff = 0;
                        rowI += diff + 0.1;
                    }
                }
                return localSum + rowI;
            }, localSum =>
            {
                double old;
                double updated;
                do
                {
                    old = Volatile.Read(ref totalIntensity);
                    updated = old + localSum;
                } while (Interlocked.CompareExchange(ref totalIntensity, updated, old) != old);
            });
            sw.Stop();
            Console.WriteLine($"Checksum: {totalIntensity}");
            Console.WriteLine($"Time: {sw.ElapsedMilliseconds} ms");
        }

        static void RunParallelChannel()
        {
            int n = 1000000;
            var ch = System.Threading.Channels.Channel.CreateBounded<int>(new System.Threading.Channels.BoundedChannelOptions(1024)
            {
                SingleWriter = true,
                SingleReader = true
            });
            int total = 0;
            var sw = Stopwatch.StartNew();

            var prod = Task.Run(async () =>
            {
                for (int i = 1; i <= n; i++)
                {
                    await ch.Writer.WriteAsync(i);
                }
                ch.Writer.Complete();
            });

            var cons = Task.Run(async () =>
            {
                int s = 0;
                while (await ch.Reader.WaitToReadAsync())
                {
                    while (ch.Reader.TryRead(out int x))
                    {
                        s += (x & 1);
                    }
                }
                total = s;
            });

            Task.WaitAll(prod, cons);
            sw.Stop();
            Console.WriteLine($"Checksum: {total}");
            Console.WriteLine($"Time: {sw.ElapsedMilliseconds} ms");
        }
    }
}
