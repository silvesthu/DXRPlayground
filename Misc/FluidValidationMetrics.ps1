# Independent CPU calculations on field data exported by the native DXR fluid run.
# Fixed periodic 64x64 MAC fixture, one cell spans 1/64 unit.
if (!('FluidFieldChecks' -as [type])) {
Add-Type -TypeDefinition @'
using System;
using System.IO;

public static class FluidFieldChecks
{
    private const int N = 64, Cells = N * N;

    public sealed class Fields
    {
        public float[] Velocity, Dye, Pressure, Divergence, Display;
    }

    public static float[] ReadPacked(string path, int pixels, int channels)
    {
        byte[] bytes = File.ReadAllBytes(path);
        if (bytes.Length != pixels * channels * sizeof(float) || !BitConverter.IsLittleEndian)
            throw new InvalidDataException("Unexpected float layout in " + path);
        float[] data = new float[pixels * channels];
        Buffer.BlockCopy(bytes, 0, data, 0, bytes.Length);
        foreach (float value in data)
            if (float.IsNaN(value) || float.IsInfinity(value))
                throw new InvalidDataException("Nonfinite value in " + path);
        return data;
    }

    public static float[] ReadPair(string path, int channels)
    {
        float[] values = ReadPacked(path, Cells, channels);
        if (channels == 2) return values;
        if (channels != 4) throw new InvalidDataException("Expected RG or RGBA in " + path);
        var pair = new float[2 * Cells];
        for (int k = 0; k < Cells; k++)
        {
            pair[2 * k] = values[4 * k];
            pair[2 * k + 1] = values[4 * k + 1];
        }
        return pair;
    }

    public sealed class Metrics
    {
        public double SeedVelocityMaxError { get; set; }
        public double SeedDyeMaxError { get; set; }
        public double SeedPressureMaxMagnitude { get; set; }
        public double SeedDivergenceMaxMagnitude { get; set; }
        public double VelocityDivergenceMaxError { get; set; }
        public double ProjectionIdentityMaxError { get; set; }
        public double PreProjectionDivergenceRms { get; set; }
        public double PostProjectionDivergenceRms { get; set; }
        public double DivergenceRmsRatio { get; set; }
        public double NetDivergence { get; set; }
        public double DyeDepartureMaxError { get; set; }
        public double DyeChangeRms { get; set; }
        public double DyeRangeOvershoot { get; set; }
        public double DisplayMaxError { get; set; }
    }

    private static int Cell(int x, int y)
    {
        return ((y % N + N) % N) * N + ((x % N + N) % N);
    }

    private static double Jet(double x, double y, double center)
    {
        return Math.Exp(-70 * ((x - center) * (x - center) + (y - 0.5) * (y - 0.5)));
    }

    public static Metrics CheckSeed(Fields seed)
    {
        var result = new Metrics();
        var red = new[] { 1.0, 0.17, 0.015, 1.0 };
        var blue = new[] { 0.01, 0.65, 1.0, 1.0 };
        for (int j = 0; j < N; j++)
        for (int i = 0; i < N; i++)
        {
            int k = Cell(i, j);
            double x = (i + 0.5) / N, y = (j + 0.5) / N;
            double u = 0.22 * Math.Sin(4 * Math.PI * y);
            double v = -0.22 * Math.Sin(4 * Math.PI * x);
            result.SeedVelocityMaxError = Math.Max(result.SeedVelocityMaxError,
                Math.Max(Math.Abs(seed.Velocity[2 * k] - u), Math.Abs(seed.Velocity[2 * k + 1] - v)));

            for (int c = 0; c < 4; c++)
            {
                double dye = Jet(x, y, 0.3) * red[c] + Jet(x, y, 0.7) * blue[c];
                result.SeedDyeMaxError = Math.Max(result.SeedDyeMaxError, Math.Abs(seed.Dye[4 * k + c] - dye));
            }
            result.SeedPressureMaxMagnitude = Math.Max(result.SeedPressureMaxMagnitude, Math.Abs(seed.Pressure[k]));
            result.SeedDivergenceMaxMagnitude = Math.Max(result.SeedDivergenceMaxMagnitude,
                Math.Max(Math.Abs(seed.Divergence[2 * k]), Math.Abs(seed.Divergence[2 * k + 1])));
        }
        result.DisplayMaxError = CheckDisplay(seed);
        return result;
    }

    private static double BilinearDye(float[] dye, int c, double x, double y)
    {
        int i = (int)Math.Floor(x), j = (int)Math.Floor(y);
        double a = x - i, b = y - j;
        return (1 - a) * (1 - b) * dye[4 * Cell(i, j) + c] + a * (1 - b) * dye[4 * Cell(i + 1, j) + c]
             + (1 - a) * b * dye[4 * Cell(i, j + 1) + c] + a * b * dye[4 * Cell(i + 1, j + 1) + c];
    }

    public static Metrics CheckStep(Fields seed, Fields state, double timeStep, bool oneStep)
    {
        var result = new Metrics();
        var minimum = new[] { double.PositiveInfinity, double.PositiveInfinity, double.PositiveInfinity, double.PositiveInfinity };
        var maximum = new double[4];
        for (int k = 0; k < Cells; k++)
        for (int c = 0; c < 4; c++)
        {
            minimum[c] = Math.Min(minimum[c], seed.Dye[4 * k + c]);
            maximum[c] = Math.Max(maximum[c], seed.Dye[4 * k + c]);
        }

        double beforeSquares = 0, afterSquares = 0, dyeSquares = 0;
        for (int j = 0; j < N; j++)
        for (int i = 0; i < N; i++)
        {
            int k = Cell(i, j), left = Cell(i - 1, j), right = Cell(i + 1, j);
            int bottom = Cell(i, j - 1), top = Cell(i, j + 1);
            double u = state.Velocity[2 * k], v = state.Velocity[2 * k + 1];
            double uLeft = state.Velocity[2 * left], vBottom = state.Velocity[2 * bottom + 1];
            double dBefore = state.Divergence[2 * k], dAfter = state.Divergence[2 * k + 1];
            double velocityDivergence = N * ((u - uLeft) + (v - vBottom));

            double p = state.Pressure[k];
            double lap = N * N * (((double)state.Pressure[left] - p) + ((double)state.Pressure[right] - p)
                                + ((double)state.Pressure[bottom] - p) + ((double)state.Pressure[top] - p));
            result.VelocityDivergenceMaxError = Math.Max(result.VelocityDivergenceMaxError, Math.Abs(velocityDivergence - dAfter));
            result.ProjectionIdentityMaxError = Math.Max(result.ProjectionIdentityMaxError, Math.Abs(dBefore - lap - velocityDivergence));
            beforeSquares += dBefore * dBefore;
            afterSquares += velocityDivergence * velocityDivergence;
            result.NetDivergence += velocityDivergence / Cells;

            // A cell-center samples the mean of its two faces in each direction.
            // At step 1 the seed dye already equals the source, so injection does not change it.
            double fromX = i - timeStep * N * 0.5 * (u + uLeft);
            double fromY = j - timeStep * N * 0.5 * (v + vBottom);
            for (int c = 0; c < 4; c++)
            {
                double dye = state.Dye[4 * k + c];
                if (oneStep)
                {
                    double predicted = BilinearDye(seed.Dye, c, fromX, fromY);
                    result.DyeDepartureMaxError = Math.Max(result.DyeDepartureMaxError, Math.Abs(predicted - dye));
                }
                double delta = dye - seed.Dye[4 * k + c];
                dyeSquares += delta * delta;
                result.DyeRangeOvershoot = Math.Max(result.DyeRangeOvershoot, Math.Max(dye - maximum[c], minimum[c] - dye));
            }
        }
        result.PreProjectionDivergenceRms = Math.Sqrt(beforeSquares / Cells);
        result.PostProjectionDivergenceRms = Math.Sqrt(afterSquares / Cells);
        result.DivergenceRmsRatio = result.PostProjectionDivergenceRms / result.PreProjectionDivergenceRms;
        result.DyeChangeRms = Math.Sqrt(dyeSquares / (4 * Cells));
        result.DisplayMaxError = CheckDisplay(state);
        return result;
    }

    public static Fields BypassProjection(Fields state)
    {
        // Reconstruct the pre-projection field using captured velocity and pressure.
        var velocity = (float[])state.Velocity.Clone();
        var divergence = (float[])state.Divergence.Clone();
        for (int j = 0; j < N; j++)
        for (int i = 0; i < N; i++)
        {
            int k = Cell(i, j);
            double p = state.Pressure[k];
            velocity[2 * k] += (float)(N * (state.Pressure[Cell(i + 1, j)] - p));
            velocity[2 * k + 1] += (float)(N * (state.Pressure[Cell(i, j + 1)] - p));
            divergence[2 * k + 1] = divergence[2 * k];
        }
        return new Fields { Velocity = velocity, Divergence = divergence, Pressure = new float[Cells],
                            Dye = state.Dye, Display = state.Display };
    }

    public sealed class ImageMetrics
    {
        public double ReferenceMean { get; set; }
        public double CandidateMean { get; set; }
        public double Rmse { get; set; }
        public double WallNrmse { get; set; }
        public double WallRmse { get; set; }
        public double MaxDifference { get; set; }
        public int MaxX { get; set; }
        public int MaxY { get; set; }
    }

    public static ImageMetrics CompareImages(float[] reference, float[] candidate, int width, int height)
    {
        var result = new ImageMetrics();
        double squares = 0, wallSquares = 0, wallPower = 0;
        // Interior of the Cornell back wall at 320x180, below the light and above the blocks.
        const int x0 = 140, x1 = 180, y0 = 60, y1 = 80;
        for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++)
        for (int c = 0; c < 3; c++)
        {
            int offset = (y * width + x) * 4 + c;
            double a = reference[offset], b = candidate[offset];
            double abs = Math.Abs(a - b);
            result.ReferenceMean += a;
            result.CandidateMean += b;
            squares += abs * abs;
            if (x >= x0 && x < x1 && y >= y0 && y < y1)
            {
                wallSquares += abs * abs;
                wallPower += a * a;
            }
            if (abs > result.MaxDifference)
            {
                result.MaxDifference = abs;
                result.MaxX = x;
                result.MaxY = y;
            }
        }
        int samples = width * height * 3;
        result.ReferenceMean /= samples;
        result.CandidateMean /= samples;
        result.Rmse = Math.Sqrt(squares / samples);
        result.WallRmse = Math.Sqrt(wallSquares / ((x1 - x0) * (y1 - y0) * 3));
        result.WallNrmse = wallPower > 0 ? Math.Sqrt(wallSquares / wallPower) : 0.0;
        return result;
    }

    private static double CheckDisplay(Fields state)
    {
        var offset = new[] { 0.025, 0.035, 0.075 };
        double error = 0;
        for (int k = 0; k < Cells; k++)
        {
            for (int c = 0; c < 3; c++)
            {
                double expected = Math.Min(1, Math.Max(0, offset[c] + 1.6 * state.Dye[4 * k + c]));
                error = Math.Max(error, Math.Abs(expected - state.Display[4 * k + c]));
            }
            error = Math.Max(error, Math.Abs(state.Display[4 * k + 3] - 1.0));
        }
        return error;
    }
}
'@
}
