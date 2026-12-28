import { useCallback, useEffect, useRef, useState } from "react";
import { Camera, Download, Radio } from "lucide-react";
import { Button } from "@/components/ui/button";
import { api, ApiError } from "@/lib/api";

const LIVE_INTERVAL_MS = 2000;

// GET /api/lcd-screenshot sends the colour LCD frame as a BMP image
async function drawFrame(canvas: HTMLCanvasElement, bmp: Blob) {
  const image = await createImageBitmap(bmp);
  canvas.width = image.width;
  canvas.height = image.height;
  canvas.getContext("2d")?.drawImage(image, 0, 0);
  image.close();
}

function timestamp(): string {
  const d = new Date();
  const p = (n: number) => String(n).padStart(2, "0");
  return `${d.getFullYear()}${p(d.getMonth() + 1)}${p(d.getDate())}-${p(d.getHours())}${p(d.getMinutes())}${p(d.getSeconds())}`;
}

export function LcdScreenshot() {
  const canvasRef = useRef<HTMLCanvasElement>(null);
  const [hasFrame, setHasFrame] = useState(false);
  const [error, setError] = useState("");
  const [loading, setLoading] = useState(false);
  const [live, setLive] = useState(false);

  const capture = useCallback(async () => {
    setLoading(true);
    try {
      const bmp = await api.getLcdScreenshot();
      if (canvasRef.current) await drawFrame(canvasRef.current, bmp);
      setHasFrame(true);
      setError("");
    } catch (err) {
      setError(
        err instanceof ApiError && err.status === 503
          ? "The LCD has not drawn a frame yet"
          : err instanceof Error
            ? err.message
            : "Capture failed"
      );
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    if (!live) return;
    capture();
    const id = setInterval(capture, LIVE_INTERVAL_MS);
    return () => clearInterval(id);
  }, [live, capture]);

  const download = () => {
    canvasRef.current?.toBlob((blob) => {
      if (!blob) return;
      const url = URL.createObjectURL(blob);
      const a = document.createElement("a");
      a.href = url;
      a.download = `esp32kiln-lcd-${timestamp()}.png`;
      a.click();
      URL.revokeObjectURL(url);
    }, "image/png");
  };

  return (
    <div className="rounded-lg border border-border bg-card p-4 md:col-span-2">
      <div className="flex flex-wrap items-center justify-between gap-2 mb-4">
        <h2 className="font-heading text-sm font-semibold text-foreground">LCD Screenshot</h2>
        <div className="flex flex-wrap gap-2">
          <Button size="sm" variant="outline" onClick={capture} disabled={loading || live}>
            <Camera className="h-4 w-4 mr-2" />
            Capture
          </Button>
          <Button size="sm" variant={live ? "default" : "outline"} onClick={() => setLive((v) => !v)}>
            <Radio className="h-4 w-4 mr-2" />
            {live ? "Live: on" : "Live: off"}
          </Button>
          <Button size="sm" variant="outline" onClick={download} disabled={!hasFrame}>
            <Download className="h-4 w-4 mr-2" />
            Download PNG
          </Button>
        </div>
      </div>

      <div className="overflow-x-auto">
        <canvas
          ref={canvasRef}
          aria-label="LCD screenshot"
          className={hasFrame ? "block max-w-full border border-border" : "hidden"}
          style={{ imageRendering: "pixelated" }}
        />
      </div>
      {!hasFrame && !error && (
        <p className="text-sm text-muted-foreground">
          Capture shows the last frame drawn on the kiln's LCD. Live refreshes it every 2 seconds.
        </p>
      )}
      {error && <p className="text-sm text-destructive">{error}</p>}
    </div>
  );
}
