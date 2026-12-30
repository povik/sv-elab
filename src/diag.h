//
// Yosys slang frontend
//
// Copyright Martin Povišer <povik@cutebit.org>
// Distributed under the terms of the ISC license, see LICENSE
//
#pragma once
#include "slang/diagnostics/DiagnosticEngine.h"
#include "slang/diagnostics/Diagnostics.h"

namespace slang_frontend {
namespace diag {
extern slang::DiagCode IffUnsupported;
extern slang::DiagCode SignalSensitivityAmbiguous;
extern slang::DiagCode EdgeImplicitMixing;
extern slang::DiagCode GenericTimingUnsyn;
extern slang::DiagCode BothEdgesUnsupported;
extern slang::DiagCode WaitStatementUnsupported;
extern slang::DiagCode NoteSignalEvent;
extern slang::DiagCode ExpectingIfElseAload;
extern slang::DiagCode NoteDuplicateEdgeSense;
extern slang::DiagCode IfElseAloadPolarity;
extern slang::DiagCode IfElseAloadMismatch;
extern slang::DiagCode LatchNotInferred;
extern slang::DiagCode MissingAload;
extern slang::DiagCode NoteProcessDriver;
extern slang::DiagCode AlwaysFFBadTiming;
extern slang::DiagCode MissingStopCondition;
extern slang::DiagCode BadMemoryExpr;
extern slang::DiagCode MemoryNotInferred;
extern slang::DiagCode NoteUsageBlame;
extern slang::DiagCode UnrollLimitExhausted;
extern slang::DiagCode NoteLoopContributes;
extern slang::DiagCode NonconstWildcardEq;
extern slang::DiagCode AssertionUnsupported;
extern slang::DiagCode LangFeatureUnsupported;
extern slang::DiagCode UnsupportedLhs;
// to be retired once we get slang 12.3 with -Wlhs-pattern-width
extern slang::DiagCode AssignmentPatternWidthMismatch;
extern slang::DiagCode ArgumentTypeUnsupported;
extern slang::DiagCode MultiportUnsupported;
extern slang::DiagCode UnsupportedBlackboxConnection;
extern slang::DiagCode UnsupportedPortDirection;
extern slang::DiagCode ModportRequired;
extern slang::DiagCode FixedSizeRequired;
extern slang::DiagCode HighAloadCount;
extern slang::DiagCode BadInlinedPortConnection;
extern slang::DiagCode NoParamsOnUnkBboxes;
extern slang::DiagCode BboxTypeParameter;
extern slang::DiagCode BboxExportPortWidths;
extern slang::DiagCode NoteIgnoreInitial;
extern slang::DiagCode PortCorrespondence;
extern slang::DiagCode UnsynthesizableFeature;
extern slang::DiagCode SVAUnsupported;
extern slang::DiagCode ExpectStatementUnsupported;
extern slang::DiagCode ProgramUnsupported;
extern slang::DiagCode ForbiddenDemotion;
extern slang::DiagCode UdpUnsupported;
extern slang::DiagCode PrimTypeUnsupported;
extern slang::DiagCode ReferenceAcrossKeptHierBoundary;
extern slang::DiagCode NoteModuleBlackboxBecauseAttribute;
extern slang::DiagCode NoteModuleBlackboxBecauseEmpty;
extern slang::DiagCode NoteModuleNotDissolvedBecauseBlackbox;
extern slang::DiagCode NoteModuleNotDissolvedBecauseKeepHierarchy;
extern slang::DiagCode NoteModuleNotDissolvedBecauseInOut;
extern slang::DiagCode NoteModuleNotDissolvedBecauseAttribute;
extern slang::DiagCode BlockingAssignmentAfterNonblocking;
extern slang::DiagCode NonblockingAssignmentAfterBlocking;
extern slang::DiagCode NotePreviousAssignment;
extern slang::DiagCode NetTypeUnsupported;
extern slang::DiagCode RefUnsupported;
extern slang::DiagCode InlinedInOutUnsupported;
extern slang::DiagCode PastGatingClockingUnsupported;
extern slang::DiagCode CallDepthLimitReached;
extern slang::DiagCode NoteCallChain;
extern slang::DiagCode SystemFunctionRequireClockedBlock;
extern slang::DiagCode UnsupportedBitConversion;
extern slang::DiagCode MultiPortConversion;
extern slang::DiagCode InputPortCannotBeSpecialNet;
extern slang::DiagCode ReadingNetStateFromInitialBlockUnsupported;
extern slang::DiagCode NonblockingAssignInInitialUnsupported;
extern slang::DiagCode ErrorNonconstantInitialEval;
extern slang::DiagCode DeprecatedOption;
extern slang::DiagCode GuessingInputPort;
extern slang::DiagCode UnsupportedSystemTask;
extern slang::DiagCode UnsupportedSVAFeature;
extern slang::DiagCode RepetitionsUnsupported;
extern slang::DiagCode SVAClockingRequiresEdge;
extern slang::DiagCode ErrorNonconstantArgument;
extern slang::DiagCode ReadmemFileNotFound;
extern slang::DiagCode ReadmemInvalidAddress;
extern slang::DiagCode ReadmemAddressOutsideOfRange;
extern slang::DiagCode ReadmemWordsRangeMismatch;
extern slang::DiagCode ReadmemBadBinaryDigit;
extern slang::DiagCode NoIgnoreUnknownModules;
extern slang::DiagCode HierarchicalRefOutsideModulesUnsupported;
extern slang::DiagCode HighImpedanceUnsupported;
extern slang::DiagCode IfacePortUnsupported;
extern slang::DiagCode OptionRequiresStandaloneSlang;
extern slang::DiagCode InvalidSpecifyDelayCount;
extern slang::DiagCode SpecifyExtraDelaysIgnored;
extern slang::DiagCode SpecifyParallelWidthMismatch;
extern slang::DiagCode SpecifyRuleUnsupported;
extern slang::DiagCode SpecifyRuleArgumentsUnsupported;
extern slang::DiagCode SpecifyRuleMissingArgument;
extern slang::DiagCode SpecifyRuleEdgeUnsupported;
extern slang::DiagCode FailedSetResetInference;
extern slang::DiagCode NoteAsynchronousBranchAssign;
extern slang::DiagCode NoteMissingAsynchronousAssign;
extern slang::DiagCode NoteSynchronousBranchAssign;
extern slang::DiagCode DualEdgeSetResetUnsupported;
extern slang::DiagCode SrcAttributeNotString;

void setup_messages(slang::DiagnosticEngine &engine);
}; // namespace diag
}; // namespace slang_frontend
