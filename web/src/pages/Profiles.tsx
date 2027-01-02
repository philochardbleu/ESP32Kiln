import { PageHeader } from "@/components/PageHeader";
import { Button } from "@/components/ui/button";
import { Input } from "@/components/ui/input";
import { Table, TableBody, TableCell, TableHead, TableHeader, TableRow } from "@/components/ui/table";
import { FileText, Download, Pencil, Plus, Trash2, Upload } from "lucide-react";
import { useQuery, useMutation, useQueryClient } from "@tanstack/react-query";
import { api } from "@/lib/api";
import { ProfileEditor } from "@/components/ProfileEditor";
import { decodeText, nameError, newStep, parseProfile, type Profile } from "@/lib/profile";
import { useRef, useState } from "react";
import { toast } from "sonner";

const Profiles = () => {
  const queryClient = useQueryClient();
  const fileRef = useRef<HTMLInputElement>(null);

  const [editing, setEditing] = useState<{ name: string | null; profile: Profile } | null>(null);

  const { data: programs = [], isLoading } = useQuery({
    queryKey: ["programs"],
    queryFn: api.getPrograms,
  });

  const loadMutation = useMutation({
    mutationFn: api.loadProgram,
    onSuccess: () => toast.success("Program loaded"),
    onError: (e: Error) => toast.error(e.message),
  });

  const deleteMutation = useMutation({
    mutationFn: api.deleteProgram,
    onSuccess: () => {
      queryClient.invalidateQueries({ queryKey: ["programs"] });
      toast.success("Program deleted");
    },
    onError: (e: Error) => toast.error(e.message),
  });

  const uploadMutation = useMutation({
    mutationFn: async (file: File) => {
      const problem = nameError(file.name.replace(/\.[^.]*$/, ""));
      if (problem) throw new Error(problem);
      return api.uploadProgram(new File([decodeText(await file.arrayBuffer())], file.name, { type: "text/plain" }));
    },
    onSuccess: () => {
      queryClient.invalidateQueries({ queryKey: ["programs"] });
      toast.success("Program uploaded");
      if (fileRef.current) fileRef.current.value = "";
    },
    onError: (e: Error) => toast.error(e.message),
  });

  const editMutation = useMutation({
    mutationFn: api.getProgramFile,
    onSuccess: (text, name) => setEditing({ name, profile: parseProfile(text) }),
    onError: (e: Error) => toast.error(e.message),
  });

  const saveProgram = async (name: string, text: string) => {
    await api.uploadProgram(new File([text], name, { type: "text/plain" }));
    queryClient.invalidateQueries({ queryKey: ["programs"] });
    toast.success(`${name} saved. Press Load to use it.`);
    setEditing(null);
  };

  const handleUpload = (e: React.FormEvent) => {
    e.preventDefault();
    const file = fileRef.current?.files?.[0];
    if (file) uploadMutation.mutate(file);
  };

  if (editing) {
    return (
      <div className="space-y-6">
        <PageHeader title="Temperature Profiles" breadcrumbs={[{ label: "Profiles" }]} />
        <ProfileEditor
          fileName={editing.name}
          initial={editing.profile}
          existing={programs.map((p) => p.name)}
          onSave={saveProgram}
          onClose={() => setEditing(null)}
        />
      </div>
    );
  }

  return (
    <div className="space-y-6">
      <PageHeader title="Temperature Profiles" breadcrumbs={[{ label: "Profiles" }]} />

      <Button
        className="font-heading text-sm"
        onClick={() => setEditing({ name: null, profile: { description: "", notes: "", steps: [newStep()] } })}
      >
        <Plus className="h-4 w-4 mr-1" /> New
      </Button>

      <div className="rounded-lg border border-border bg-card overflow-hidden">
        <Table>
          <TableHeader>
            <TableRow className="bg-muted/50">
              <TableHead className="font-heading text-xs">Name</TableHead>
              <TableHead className="font-heading text-xs">Size</TableHead>
              <TableHead className="font-heading text-xs">Description</TableHead>
              <TableHead className="font-heading text-xs text-right">Actions</TableHead>
            </TableRow>
          </TableHeader>
          <TableBody>
            {isLoading ? (
              <TableRow><TableCell colSpan={4} className="text-center text-muted-foreground">Loading...</TableCell></TableRow>
            ) : programs.length === 0 ? (
              <TableRow><TableCell colSpan={4} className="text-center text-muted-foreground py-8">No programs found. Press New, or upload a program file below.</TableCell></TableRow>
            ) : programs.map((p) => (
              <TableRow key={p.name}>
                <TableCell>
                  <div className="flex items-center gap-2">
                    <FileText className="h-4 w-4 text-primary" />
                    <span className="font-mono text-sm">{p.name}</span>
                  </div>
                </TableCell>
                <TableCell className="font-mono text-sm text-muted-foreground">{p.size}</TableCell>
                <TableCell className="text-sm text-muted-foreground">{p.description.replace(/^#\s*/, "")}</TableCell>
                <TableCell className="text-right">
                  <div className="flex justify-end gap-2">
                    <Button variant="ghost" size="sm" className="text-primary hover:text-primary" onClick={() => loadMutation.mutate(p.name)}>
                      <Download className="h-3.5 w-3.5 mr-1" /> Load
                    </Button>
                    <Button variant="ghost" size="sm" disabled={editMutation.isPending} onClick={() => editMutation.mutate(p.name)}>
                      <Pencil className="h-3.5 w-3.5 mr-1" /> Edit
                    </Button>
                    <Button variant="ghost" size="sm" className="text-destructive hover:text-destructive" onClick={() => deleteMutation.mutate(p.name)}>
                      <Trash2 className="h-3.5 w-3.5 mr-1" /> Delete
                    </Button>
                  </div>
                </TableCell>
              </TableRow>
            ))}
          </TableBody>
        </Table>
      </div>

      <div className="rounded-lg border-2 border-dashed border-warning/40 bg-warning/5 p-6">
        <h2 className="font-heading text-sm font-semibold text-foreground mb-3">
          <Upload className="inline h-4 w-4 mr-2 text-warning" />
          Upload New Program
        </h2>
        <form onSubmit={handleUpload} className="flex flex-col sm:flex-row gap-3">
          <Input type="file" ref={fileRef} name="file" accept=".txt,.ino" className="flex-1" />
          <Button type="submit" className="font-heading text-sm" disabled={uploadMutation.isPending}>
            {uploadMutation.isPending ? "Uploading..." : "Upload"}
          </Button>
        </form>
      </div>
    </div>
  );
};

export default Profiles;
