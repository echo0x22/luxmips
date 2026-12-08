#!/usr/bin/env python3
"""Build the UPnP service descriptions read by control points."""
from pathlib import Path
import sys
import xml.etree.ElementTree as ET

out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)

# Each argument maps to a state variable. A leading + marks an output.
instance = "InstanceID:A_ARG_TYPE_InstanceID"
transport = {
    "SetAVTransportURI": f"{instance} CurrentURI:AVTransportURI CurrentURIMetaData:AVTransportURIMetaData",
    "Play": f"{instance} Speed:TransportPlaySpeed",
    "Stop": instance,
    "GetTransportInfo": f"{instance} +CurrentTransportState:TransportState +CurrentTransportStatus:TransportStatus +CurrentSpeed:TransportPlaySpeed",
    "GetPositionInfo": f"{instance} +Track:CurrentTrack +TrackDuration:CurrentTrackDuration +TrackMetaData:CurrentTrackMetaData +TrackURI:CurrentTrackURI +RelTime:RelativeTimePosition +AbsTime:AbsoluteTimePosition +RelCount:RelativeCounterPosition +AbsCount:AbsoluteCounterPosition",
    "GetMediaInfo": f"{instance} +NrTracks:NumberOfTracks +MediaDuration:CurrentMediaDuration +CurrentURI:AVTransportURI +CurrentURIMetaData:AVTransportURIMetaData +NextURI:NextAVTransportURI +NextURIMetaData:NextAVTransportURIMetaData +PlayMedium:PlaybackStorageMedium +RecordMedium:RecordStorageMedium +WriteStatus:RecordMediumWriteStatus",
    "GetDeviceCapabilities": f"{instance} +PlayMedia:PossiblePlaybackStorageMedia +RecMedia:PossibleRecordStorageMedia +RecQualityModes:PossibleRecordQualityModes",
    "GetTransportSettings": f"{instance} +PlayMode:CurrentPlayMode +RecQualityMode:CurrentRecordQualityMode",
    "GetCurrentTransportActions": f"{instance} +Actions:CurrentTransportActions",
}
rendering = {
    "ListPresets": f"{instance} +CurrentPresetNameList:PresetNameList",
    "SelectPreset": f"{instance} PresetName:A_ARG_TYPE_PresetName",
    "GetMute": f"{instance} Channel:A_ARG_TYPE_Channel +CurrentMute:Mute",
    "SetMute": f"{instance} Channel:A_ARG_TYPE_Channel DesiredMute:Mute",
    "SetVolume": f"{instance} Channel:A_ARG_TYPE_Channel DesiredVolume:Volume",
    "GetVolume": f"{instance} Channel:A_ARG_TYPE_Channel +CurrentVolume:Volume",
}
connection = {
    "GetProtocolInfo": "+Source:SourceProtocolInfo +Sink:SinkProtocolInfo",
    "GetCurrentConnectionIDs": "+ConnectionIDs:CurrentConnectionIDs",
    "GetCurrentConnectionInfo":
        "ConnectionID:A_ARG_TYPE_ConnectionID +RcsID:A_ARG_TYPE_RcsID +AVTransportID:A_ARG_TYPE_AVTransportID "
        "+ProtocolInfo:A_ARG_TYPE_ProtocolInfo +PeerConnectionManager:A_ARG_TYPE_ConnectionManager "
        "+PeerConnectionID:A_ARG_TYPE_ConnectionID +Direction:A_ARG_TYPE_Direction +Status:A_ARG_TYPE_ConnectionStatus",
}
types = {
    "A_ARG_TYPE_InstanceID": "ui4", "CurrentTrack": "ui4", "NumberOfTracks": "ui4",
    "RelativeCounterPosition": "i4", "AbsoluteCounterPosition": "i4", "A_ARG_TYPE_ConnectionID": "i4",
    "A_ARG_TYPE_RcsID": "i4", "A_ARG_TYPE_AVTransportID": "i4", "Mute": "boolean", "Volume": "ui2",
    "AVTransportURI": "uri", "NextAVTransportURI": "uri", "CurrentTrackURI": "uri",
}
values = {
    "TransportState": ["STOPPED", "PLAYING", "TRANSITIONING", "NO_MEDIA_PRESENT"],
    "TransportStatus": ["OK", "ERROR_OCCURRED"], "TransportPlaySpeed": ["1"],
    "PlaybackStorageMedium": ["NETWORK", "NONE"], "RecordStorageMedium": ["NOT_IMPLEMENTED"],
    "RecordMediumWriteStatus": ["NOT_IMPLEMENTED"], "CurrentPlayMode": ["NORMAL"],
    "CurrentRecordQualityMode": ["NOT_IMPLEMENTED"], "A_ARG_TYPE_Channel": ["Master"],
    "A_ARG_TYPE_PresetName": ["FactoryDefaults"], "A_ARG_TYPE_Direction": ["Input", "Output"],
    "A_ARG_TYPE_ConnectionStatus": ["OK", "Unknown", "ContentFormatMismatch", "InsufficientBandwidth", "UnreliableChannel"],
}
def put(parent, tag, text):
    ET.SubElement(parent, tag).text = text

for service, actions, events in (
    ("AVTransport", transport, ["LastChange"]),
    ("RenderingControl", rendering, ["LastChange"]),
    ("ConnectionManager", connection, ["SourceProtocolInfo", "SinkProtocolInfo", "CurrentConnectionIDs"]),
):
    root = ET.Element("scpd", xmlns="urn:schemas-upnp-org:service-1-0")
    version = ET.SubElement(root, "specVersion")
    put(version, "major", "1")
    put(version, "minor", "0")
    action_list = ET.SubElement(root, "actionList")
    used = dict.fromkeys(events)
    for name, arguments in actions.items():
        action = ET.SubElement(action_list, "action")
        put(action, "name", name)
        arg_list = ET.SubElement(action, "argumentList")
        for arg in arguments.split():
            direction = "out" if arg.startswith("+") else "in"
            name, var = arg.lstrip("+").split(":")
            item = ET.SubElement(arg_list, "argument")
            put(item, "name", name)
            put(item, "direction", direction)
            put(item, "relatedStateVariable", var)
            used[var] = None
    table = ET.SubElement(root, "serviceStateTable")
    for name in used:
        var = ET.SubElement(table, "stateVariable", sendEvents="yes" if name in events else "no")
        put(var, "name", name)
        put(var, "dataType", types.get(name, "string"))
        if name == "Volume":
            allowed = ET.SubElement(var, "allowedValueRange")
            for tag, number in (("minimum", "0"), ("maximum", "30"), ("step", "1")):
                put(allowed, tag, number)
        if name in values:
            allowed = ET.SubElement(var, "allowedValueList")
            for value in values[name]:
                put(allowed, "allowedValue", value)
    ET.indent(root)
    ET.ElementTree(root).write(out / f"{service}.xml", encoding="utf-8", xml_declaration=True)
