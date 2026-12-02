"""make_unattend.py OUTDIR -- writes OUTDIR/autounattend.xml for an
unattended Windows 7 x64 install into the test VM (local account tester,
password tester, auto-logon, test signing on, the repository's test
certificate trusted). Put it on unattend.iso, for example
    hdiutil makehybrid -iso -joliet -o "$VM/unattend.iso" OUTDIR
The product key is read from WIN7_PRODUCT_KEY_FILE (default
temp/Product Key.txt) and never printed.

SPDX-License-Identifier: BSD-3-Clause"""
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
keyfile = os.environ.get("WIN7_PRODUCT_KEY_FILE") or os.path.join(here, "..", "..", "..", "temp", "Product Key.txt")
text = open(keyfile, encoding="utf-8-sig").read().upper()
keys = re.findall(r"[A-Z0-9]{5}(?:-[A-Z0-9]{5}){4}", text)
if len(keys) != 1:
    sys.exit("expected exactly one product key in " + keyfile)
key = keys[0]

C = ('processorArchitecture="amd64" publicKeyToken="31bf3856ad364e35" language="neutral" '
     'versionScope="nonSxS" xmlns:wcm="http://schemas.microsoft.com/WMIConfig/2002/State"')
FIND = r"for %d in (D E F G H I J K) do if exist %d:\viogpuxp-test\{0} call %d:\viogpuxp-test\{0} %d:"

xml = f"""<?xml version="1.0" encoding="utf-8"?>
<unattend xmlns="urn:schemas-microsoft-com:unattend">
  <settings pass="windowsPE">
    <component name="Microsoft-Windows-International-Core-WinPE" {C}>
      <SetupUILanguage><UILanguage>en-US</UILanguage></SetupUILanguage>
      <InputLocale>en-US</InputLocale>
      <SystemLocale>en-US</SystemLocale>
      <UILanguage>en-US</UILanguage>
      <UserLocale>en-US</UserLocale>
    </component>
    <component name="Microsoft-Windows-Setup" {C}>
      <DiskConfiguration>
        <WillShowUI>OnError</WillShowUI>
        <Disk wcm:action="add">
          <DiskID>0</DiskID>
          <WillWipeDisk>true</WillWipeDisk>
          <CreatePartitions>
            <CreatePartition wcm:action="add"><Order>1</Order><Type>Primary</Type><Extend>true</Extend></CreatePartition>
          </CreatePartitions>
          <ModifyPartitions>
            <ModifyPartition wcm:action="add"><Order>1</Order><PartitionID>1</PartitionID><Active>true</Active><Format>NTFS</Format><Label>Windows</Label><Letter>C</Letter></ModifyPartition>
          </ModifyPartitions>
        </Disk>
      </DiskConfiguration>
      <ImageInstall>
        <OSImage>
          <InstallFrom><MetaData wcm:action="add"><Key>/IMAGE/INDEX</Key><Value>4</Value></MetaData></InstallFrom>
          <InstallTo><DiskID>0</DiskID><PartitionID>1</PartitionID></InstallTo>
          <WillShowUI>OnError</WillShowUI>
        </OSImage>
      </ImageInstall>
      <UserData>
        <AcceptEula>true</AcceptEula>
        <FullName>Tester</FullName>
        <ProductKey><Key>{key}</Key><WillShowUI>OnError</WillShowUI></ProductKey>
      </UserData>
    </component>
  </settings>
  <settings pass="specialize">
    <component name="Microsoft-Windows-Shell-Setup" {C}>
      <ComputerName>WIN7-VIOGPU</ComputerName>
      <TimeZone>UTC</TimeZone>
    </component>
    <component name="Microsoft-Windows-Deployment" {C}>
      <RunSynchronous>
        <RunSynchronousCommand wcm:action="add">
          <Order>1</Order>
          <Path>cmd /c {FIND.format("specialize.cmd")}</Path>
        </RunSynchronousCommand>
      </RunSynchronous>
    </component>
  </settings>
  <settings pass="oobeSystem">
    <component name="Microsoft-Windows-International-Core" {C}>
      <InputLocale>en-US</InputLocale>
      <SystemLocale>en-US</SystemLocale>
      <UILanguage>en-US</UILanguage>
      <UserLocale>en-US</UserLocale>
    </component>
    <component name="Microsoft-Windows-Shell-Setup" {C}>
      <OOBE>
        <HideEULAPage>true</HideEULAPage>
        <NetworkLocation>Work</NetworkLocation>
        <ProtectYourPC>3</ProtectYourPC>
        <SkipMachineOOBE>true</SkipMachineOOBE>
        <SkipUserOOBE>true</SkipUserOOBE>
      </OOBE>
      <UserAccounts>
        <LocalAccounts>
          <LocalAccount wcm:action="add">
            <Name>tester</Name>
            <Group>Administrators</Group>
            <Password><Value>tester</Value><PlainText>true</PlainText></Password>
          </LocalAccount>
        </LocalAccounts>
      </UserAccounts>
      <AutoLogon>
        <Enabled>true</Enabled>
        <Username>tester</Username>
        <Password><Value>tester</Value><PlainText>true</PlainText></Password>
        <LogonCount>999</LogonCount>
      </AutoLogon>
      <FirstLogonCommands>
        <SynchronousCommand wcm:action="add">
          <Order>1</Order>
          <CommandLine>cmd /c {FIND.format("firstlogon.cmd")}</CommandLine>
          <Description>viogpu test setup</Description>
        </SynchronousCommand>
      </FirstLogonCommands>
      <TimeZone>UTC</TimeZone>
    </component>
  </settings>
</unattend>
"""
out = sys.argv[1]
os.makedirs(out, exist_ok=True)
with open(os.path.join(out, "autounattend.xml"), "w", encoding="utf-8") as f:
    f.write(xml)
print("wrote", os.path.join(out, "autounattend.xml"))
