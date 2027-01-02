import { useMemo, useState } from "react";
import { ArrowDown, ArrowUp, Plus, Save, Trash2, X } from "lucide-react";
import { CartesianGrid, Line, LineChart, ResponsiveContainer, Tooltip, XAxis, YAxis } from "recharts";
import { Button } from "@/components/ui/button";
import { Input } from "@/components/ui/input";
import { Label } from "@/components/ui/label";
import { Textarea } from "@/components/ui/textarea";
import { cn } from "@/lib/utils";
import {
  MAX_NAME, MAX_STEPS, formatDuration, formatProfile, isTemp, isTime, lineToStep, nameError, newStep,
  profileCurve, profileError, totalMinutes, type Profile, type ProfileStep,
} from "@/lib/profile";

interface ProfileEditorProps {
  fileName: string | null; // null: new program
  initial: Profile;
  existing: string[];
  onSave: (fileName: string, text: string) => Promise<unknown>;
  onClose: () => void;
}

const COLUMNS = "sm:grid-cols-[2rem_6rem_6rem_6rem_1fr_auto]";

export function ProfileEditor({ fileName, initial, existing, onSave, onClose }: ProfileEditorProps) {
  const extension = fileName && !fileName.endsWith(".txt") ? "" : ".txt";
  const [name, setName] = useState(fileName ? fileName.replace(/\.txt$/, "") : "");
  const [profile, setProfile] = useState(initial);
  const [error, setError] = useState<string | null>(null);
  const [saving, setSaving] = useState(false);

  const { steps } = profile;
  const curve = useMemo(() => profileCurve(steps), [steps]);

  const change = (p: Partial<Profile>) => {
    setProfile((old) => ({ ...old, ...p }));
    setError(null);
  };
  const changeStep = (id: number, p: Partial<ProfileStep>) =>
    change({ steps: steps.map((s) => (s.id === id ? { ...s, ...p } : s)) });
  const moveStep = (index: number, to: number) => {
    const list = [...steps];
    list.splice(to, 0, ...list.splice(index, 1));
    change({ steps: list });
  };

  const save = async (e: React.FormEvent) => {
    e.preventDefault();
    const target = name.trim() + extension;
    const problem =
      (target === fileName ? null : nameError(name.trim())) ??
      (target !== fileName && existing.includes(target) ? `${target} already exists, choose another name` : null) ??
      profileError(profile);
    if (problem) return setError(problem);
    const text = formatProfile(profile);
    setSaving(true);
    setError(null);
    try {
      await onSave(target, text);
    } catch (err) {
      setError(lineToStep(err instanceof Error ? err.message : "Not saved", text));
      setSaving(false);
    }
  };

  const number = (s: ProfileStep, i: number, field: "temp" | "ramp" | "hold", label: string, ok: boolean) => (
    <div>
      <span className="text-xs text-muted-foreground sm:hidden">{label}</span>
      <Input
        inputMode="numeric"
        maxLength={4}
        aria-label={`Step ${i + 1}, ${label}`}
        className={cn("font-mono", s[field] && !ok && "border-destructive")}
        value={s[field]}
        onChange={(e) => changeStep(s.id, { [field]: e.target.value })}
      />
    </div>
  );

  return (
    <form onSubmit={save} className="rounded-lg border border-border bg-card p-4 sm:p-6 space-y-5">
      <h2 className="font-heading text-sm font-semibold text-foreground">{fileName ? `Edit ${fileName}` : "New Program"}</h2>

      <div className="grid gap-4 sm:grid-cols-2">
        <div className="space-y-1.5">
          <Label htmlFor="profile-name">Name</Label>
          <div className="flex items-center gap-2">
            <Input id="profile-name" className="font-mono" maxLength={MAX_NAME + 4} value={name}
              onChange={(e) => { setName(e.target.value); setError(null); }} />
            <span className="font-mono text-sm text-muted-foreground">{extension}</span>
          </div>
          <p className="text-xs text-muted-foreground">
            {fileName ? "Change the name to save a copy." : `Up to ${MAX_NAME} letters without accents, digits, . or _`}
          </p>
        </div>
        <div className="space-y-1.5">
          <Label htmlFor="profile-description">Description</Label>
          <Input id="profile-description" maxLength={200} value={profile.description}
            onChange={(e) => change({ description: e.target.value })} />
          <p className="text-xs text-muted-foreground">Shown on the kiln screen.</p>
        </div>
      </div>

      <div className="space-y-2">
        <div className={cn("hidden sm:grid gap-2 text-xs text-muted-foreground", COLUMNS)}>
          <span>Step</span><span>Target °C</span><span>Ramp min</span><span>Hold min</span><span>Comment</span><span />
        </div>
        {steps.map((s, i) => (
          <div key={s.id} className={cn("grid grid-cols-3 gap-2 items-end sm:items-center border-b border-border pb-3 sm:border-0 sm:pb-0", COLUMNS)}>
            <span className="col-span-3 sm:col-span-1 font-mono text-sm text-muted-foreground">
              <span className="sm:hidden">Step </span>{i + 1}
            </span>
            {number(s, i, "temp", "Target °C", isTemp(s.temp))}
            {number(s, i, "ramp", "Ramp min", isTime(s.ramp))}
            {number(s, i, "hold", "Hold min", isTime(s.hold))}
            <Input className="col-span-3 sm:col-span-1" placeholder="Comment" maxLength={200} aria-label={`Step ${i + 1}, Comment`}
              value={s.comment} onChange={(e) => changeStep(s.id, { comment: e.target.value })} />
            <div className="col-span-3 sm:col-span-1 flex justify-end">
              <Button type="button" variant="ghost" size="icon" aria-label={`Move step ${i + 1} up`} disabled={i === 0} onClick={() => moveStep(i, i - 1)}>
                <ArrowUp className="h-4 w-4" />
              </Button>
              <Button type="button" variant="ghost" size="icon" aria-label={`Move step ${i + 1} down`} disabled={i === steps.length - 1} onClick={() => moveStep(i, i + 1)}>
                <ArrowDown className="h-4 w-4" />
              </Button>
              <Button type="button" variant="ghost" size="icon" className="text-destructive hover:text-destructive" aria-label={`Remove step ${i + 1}`}
                onClick={() => change({ steps: steps.filter((o) => o.id !== s.id) })}>
                <Trash2 className="h-4 w-4" />
              </Button>
            </div>
          </div>
        ))}
        <div className="flex flex-wrap items-center gap-4">
          <Button type="button" variant="outline" size="sm" disabled={steps.length >= MAX_STEPS} onClick={() => change({ steps: [...steps, newStep()] })}>
            <Plus className="h-4 w-4 mr-1" /> Add step
          </Button>
          <span className="text-sm text-muted-foreground">Total duration: {formatDuration(totalMinutes(steps))}</span>
        </div>
      </div>

      {curve.length > 1 && (
        <div className="h-56">
          <ResponsiveContainer width="100%" height="100%">
            <LineChart data={curve}>
              <CartesianGrid strokeDasharray="3 3" stroke="hsl(0, 0%, 20%)" />
              <XAxis dataKey="time" type="number" domain={["dataMin", "dataMax"]} tickFormatter={(t: number) => formatDuration(Math.round(t))} tick={{ fill: "hsl(0, 0%, 45%)", fontSize: 10 }} />
              <YAxis tick={{ fill: "hsl(0, 0%, 45%)", fontSize: 10 }} label={{ value: "°C", position: "insideLeft" }} />
              <Tooltip labelFormatter={(t: number) => formatDuration(t)} contentStyle={{ background: "hsl(var(--popover))", border: "1px solid hsl(var(--border))" }} />
              <Line type="linear" dataKey="setpoint" name="Target °C" stroke="hsl(211, 80%, 55%)" dot={false} strokeWidth={2} isAnimationActive={false} />
            </LineChart>
          </ResponsiveContainer>
        </div>
      )}

      <div className="space-y-1.5">
        <Label htmlFor="profile-notes">Notes</Label>
        <Textarea id="profile-notes" rows={3} value={profile.notes} onChange={(e) => change({ notes: e.target.value })} />
      </div>

      {error && <p role="alert" className="text-sm text-destructive">{error}</p>}

      <div className="flex gap-3">
        <Button type="submit" className="font-heading text-sm" disabled={saving}>
          <Save className="h-4 w-4 mr-1" /> {saving ? "Saving..." : "Save"}
        </Button>
        <Button type="button" variant="outline" className="font-heading text-sm" onClick={onClose}>
          <X className="h-4 w-4 mr-1" /> Cancel
        </Button>
      </div>
    </form>
  );
}
