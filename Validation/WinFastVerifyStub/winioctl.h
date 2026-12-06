#pragma once
#include <windows.h>
constexpr DWORD FSCTL_QUERY_USN_JOURNAL=0x000900f4,FSCTL_READ_FILE_USN_DATA=0x000900eb;
struct USN_JOURNAL_DATA_V0 {uint64_t UsnJournalID;int64_t FirstUsn,NextUsn,LowestValidUsn,MaxUsn;uint64_t MaximumSize,AllocationDelta;};
struct USN_RECORD_V2 {DWORD RecordLength;uint16_t MajorVersion,MinorVersion;uint64_t FileReferenceNumber,ParentFileReferenceNumber;int64_t Usn,TimeStamp;DWORD Reason,SourceInfo,SecurityId,FileAttributes;uint16_t FileNameLength,FileNameOffset;wchar_t FileName[1];};
