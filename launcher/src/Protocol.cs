using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.Serialization;
using System.Runtime.Serialization.Json;
using System.Text;

namespace OptScalerNR.Launcher
{
    [DataContract]
    public sealed class LauncherRequest
    {
        [DataMember(Name = "schema")] public int Schema = 1;
        [DataMember(Name = "requestId")] public string RequestId;
        [DataMember(Name = "action")] public string Action;
        [DataMember(Name = "gameExe")] public string GameExe;
        [DataMember(Name = "proxyChoice")] public string ProxyChoice;
        [DataMember(Name = "explicitDecisions")] public Decisions ExplicitDecisions;
        [DataMember(Name = "fingerprint")] public string Fingerprint;
        [DataMember(Name = "packageRoot")] public string PackageRoot;
        [DataMember(Name = "language")] public string Language;
        [DataMember(Name = "compatibilityFingerprint")] public string CompatibilityFingerprint;
    }

    [DataContract]
    public sealed class Decisions
    {
        [DataMember(Name = "existingInstall")] public string ExistingInstall;
        [DataMember(Name = "existingIni")] public string ExistingIni;
        [DataMember(Name = "intelModels")] public string IntelModels;
        [DataMember(Name = "optiPatcher")] public string OptiPatcher;
        [DataMember(Name = "foreignProxy")] public Dictionary<string, string> ForeignProxy;
        [DataMember(Name = "xessGroups")] public string[] XessGroups;
        [DataMember(Name = "modelSourceDll")] public string ModelSourceDll;
    }

    [DataContract]
    public sealed class LauncherResult
    {
        [DataMember(Name = "schema")] public int Schema;
        [DataMember(Name = "requestId")] public string RequestId;
        [DataMember(Name = "status")] public string Status;
        [DataMember(Name = "effectiveGameDir")] public string EffectiveGameDir;
        [DataMember(Name = "resolvedProxy")] public string ResolvedProxy;
        [DataMember(Name = "candidates")] public Candidate[] Candidates;
        [DataMember(Name = "conflicts")] public Conflict[] Conflicts;
        [DataMember(Name = "requiredDecisions")] public RequiredDecision[] RequiredDecisions;
        [DataMember(Name = "logPath")] public string LogPath;
        [DataMember(Name = "error")] public string Error;
        [DataMember(Name = "fingerprint")] public string Fingerprint;
        [DataMember(Name = "notes")] public string[] Notes;
        [DataMember(Name = "partial")] public bool Partial;
        [DataMember(Name = "recommend")] public string Recommend;
        [DataMember(Name = "games")] public GameInfo[] Games;
        [DataMember(Name = "packageRoot")] public string PackageRoot;
        [DataMember(Name = "compatibility")] public XessCompatibility Compatibility;
        [DataMember(Name = "intel")] public IntelStatusInfo Intel;
        [DataMember(Name = "reportPath")] public string ReportPath;
    }

    [DataContract]
    public sealed class IntelStatusInfo
    {
        [DataMember(Name = "runtimeReady")] public bool RuntimeReady;
        [DataMember(Name = "zeLoaderReady")] public bool ZeLoaderReady;
        [DataMember(Name = "vcReady")] public bool VcReady;
        [DataMember(Name = "gpuName")] public string GpuName;
        [DataMember(Name = "fullState")] public string FullState;
        [DataMember(Name = "fullSource")] public string FullSource;
        [DataMember(Name = "smallState")] public string SmallState;
        [DataMember(Name = "smallSource")] public string SmallSource;
        [DataMember(Name = "extractorReady")] public bool ExtractorReady;
        [DataMember(Name = "modelCacheDir")] public string ModelCacheDir;
        [DataMember(Name = "sourceDllReady")] public bool SourceDllReady;
        [DataMember(Name = "installedVersion")] public string InstalledVersion;
        [DataMember(Name = "installedProxy")] public string InstalledProxy;
        [DataMember(Name = "packageVersion")] public string PackageVersion;
    }

    [DataContract]
    public sealed class XessCompatibility
    {
        [DataMember(Name = "restoreFiles")] public string[] RestoreFiles;
        [DataMember(Name = "groups")] public XessGroup[] Groups;
        [DataMember(Name = "active")] public bool Active;
        [DataMember(Name = "fingerprint")] public string Fingerprint;
        [DataMember(Name = "evidence")] public string[] Evidence;
        [DataMember(Name = "error")] public string Error;
    }

    [DataContract]
    public sealed class XessGroup
    {
        [DataMember(Name = "id")] public string Id;
        [DataMember(Name = "ready")] public bool Ready;
        [DataMember(Name = "different")] public bool Different;
        [DataMember(Name = "files")] public XessFile[] Files;
    }

    [DataContract]
    public sealed class XessFile
    {
        [DataMember(Name = "name")] public string Name;
        [DataMember(Name = "gameVersion")] public string GameVersion;
        [DataMember(Name = "packageVersion")] public string PackageVersion;
        [DataMember(Name = "state")] public string State;
    }

    [DataContract]
    public sealed class GameInfo
    {
        [DataMember(Name = "id")] public string Id;
        [DataMember(Name = "name")] public string Name;
        [DataMember(Name = "exe")] public string Exe;
        [DataMember(Name = "source")] public string Source;
        [DataMember(Name = "installed")] public bool Installed;
        [DataMember(Name = "cover")] public string Cover;
        [DataMember(Name = "hero")] public string Hero;
        [DataMember(Name = "root", EmitDefaultValue = false)] public string Root;
        [DataMember(Name = "customName", EmitDefaultValue = false)] public string CustomName;
        [DataMember(Name = "customCover", EmitDefaultValue = false)] public string CustomCover;
        [DataMember(Name = "exeOverride", EmitDefaultValue = false)] public bool? ExeOverride;
        public string DisplayName { get { return string.IsNullOrWhiteSpace(CustomName) ? Name : CustomName; } }
        public string DisplayCover { get { return !string.IsNullOrEmpty(CustomCover) && File.Exists(CustomCover) ? CustomCover : Cover; } }
        public string DisplayHero { get { return !string.IsNullOrEmpty(CustomCover) && File.Exists(CustomCover) ? CustomCover : Hero; } }
        public string RootDirectory { get { try { return !string.IsNullOrEmpty(Root) ? Root : !string.IsNullOrEmpty(Exe) ? Path.GetDirectoryName(Exe) : null; } catch { return null; } } }
        public bool HasExecutable { get { return !string.IsNullOrEmpty(Exe) && GamePaths.CanUse(Exe); } }
    }

    [DataContract]
    public sealed class Candidate
    {
        [DataMember(Name = "name")] public string Name;
        [DataMember(Name = "rank")] public int Rank;
        [DataMember(Name = "confidence")] public string Confidence;
        [DataMember(Name = "reason")] public string Reason;
    }

    [DataContract]
    public sealed class Conflict
    {
        [DataMember(Name = "name")] public string Name;
        [DataMember(Name = "kind")] public string Kind;
        [DataMember(Name = "detail")] public string Detail;
    }

    [DataContract]
    public sealed class RequiredDecision
    {
        [DataMember(Name = "id")] public string Id;
        [DataMember(Name = "file")] public string File;
        [DataMember(Name = "prompt")] public string Prompt;
        [DataMember(Name = "options")] public string[] Options;
    }

    [DataContract]
    public sealed class EventLine
    {
        [DataMember(Name = "schema")] public int Schema;
        [DataMember(Name = "requestId")] public string RequestId;
        [DataMember(Name = "stage")] public string Stage;
        [DataMember(Name = "message")] public string Message;
    }

    public static class JsonUtil
    {
        static DataContractJsonSerializer Serializer(Type type)
        {
            return new DataContractJsonSerializer(type, new DataContractJsonSerializerSettings
            {
                UseSimpleDictionaryFormat = true
            });
        }

        public static string Write<T>(T value)
        {
            using (var stream = new MemoryStream())
            {
                Serializer(typeof(T)).WriteObject(stream, value);
                return Encoding.UTF8.GetString(stream.ToArray());
            }
        }

        public static void WriteFile<T>(string path, T value)
        {
            File.WriteAllText(path, Write(value), new UTF8Encoding(false));
        }

        public static T Read<T>(string json)
        {
            if (string.IsNullOrWhiteSpace(json)) return default(T);
            using (var stream = new MemoryStream(Encoding.UTF8.GetBytes(json)))
            {
                return (T)Serializer(typeof(T)).ReadObject(stream);
            }
        }
    }
}
