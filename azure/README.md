# Azure resources

```
HAB (Teensy 4.1) --LoRa 915 MHz--> Ground station (ESP32) --MQTT--> IoT Hub
IoT Hub --> Function: ingest_telemetry --> Table Storage (Telemetry) --> matplotlib web app
Web app / you --> Function: send_command --> IoT Hub direct method --> ESP32 --LoRa--> HAB
Function: predict_landing (stub) reads recent HAB fixes from the Telemetry table
```

| Path | Purpose |
| --- | --- |
| [infra/cloud_resources.bicep](infra/cloud_resources.bicep) | IoT Hub (F1), storage account with the `Telemetry` table, Flex Consumption Function App, App Insights |
| [infra/cloud_resources.bicepparam](infra/cloud_resources.bicepparam) | Parameters, read from environment variables |
| [functions/](functions/) | Python v2 Azure Functions |
| [example.env](example.env) | Template for `azure/.env` |
| [../.github/workflows/deploy.yaml](../.github/workflows/deploy.yaml) | CI/CD: Bicep, device registration, function publish |

## Device connectivity

Only the ESP32 has internet access, so it forwards HAB packets to IoT Hub. Two options:

- **Single connection (simplest):** the ESP32 sends everything as `ground-station-esp32` and sets `"source": "hab"` in the JSON body for forwarded HAB packets.
- **Two connections:** the ESP32 also connects with the `hab-teensy41` connection string so HAB data appears under its own device ID.

`ingest_telemetry` stores `Source` from the JSON body, falling back to `hab` when the sending device is `HAB_DEVICE_ID`.
Commands use a direct method (default name `relayToHab`) that the ESP32 firmware must handle and relay over LoRa.

## Telemetry table

| Column | Notes |
| --- | --- |
| `PartitionKey` | Source: `hab` or `ground` |
| `RowKey` | `<9999999999999 - enqueued epoch ms>_<device id>_<sequence>`, so queries return newest first |
| `EnqueuedTimeUtc`, `MessageTimestampUtc` | IoT Hub receive time; device timestamp from `ts` (if sent) |
| `Latitude`, `Longitude`, `AltitudeM`, `TemperatureC`, `PressureHpa`, `Rssi`, `Snr`, `Seq`, `SessionId`, `VelDownMps`, `AgeS` | Doubles; omitted when not sent |
| `PacketKind` | String from `pkt` (`telemetry`, `position`, `unknown`); omitted when not sent |
| `DeviceId`, `RawPayload` | Sending device and original JSON body |

Reading it from the matplotlib app (requires `DATA_READER_OBJECT_ID` to be set to your object ID; shared keys are disabled):

```python
import pandas as pd
from azure.data.tables import TableClient
from azure.identity import DefaultAzureCredential

table = TableClient(endpoint="https://loragsst.table.core.windows.net/", table_name="Telemetry", credential=DefaultAzureCredential())
df = pd.DataFrame(table.query_entities("PartitionKey eq 'hab'")).sort_values("EnqueuedTimeUtc")
```

## One-time setup

1. **Free the F1 slot.** Only one F1 IoT Hub is allowed per subscription
2. **Register resource providers.** The deployment identity only has resource-group access, so an Owner must enable these once per subscription:

   ```powershell
   'Microsoft.Web','Microsoft.Devices','Microsoft.Storage','Microsoft.Insights','Microsoft.OperationalInsights','Microsoft.AlertsManagement' |
     ForEach-Object { az provider register -n $_ }
   ```

3. **Create a deployment identity for GitHub Actions** (a user-assigned identity avoids needing app-registration rights in the university tenant):

   ```powershell
   $rg = "rg-lora-ground-station"
   az group create -n $rg -l westus
   az identity create -g $rg -n id-github-deploy
   # The org's OIDC subject includes immutable owner/repo IDs (copy it from an AADSTS700213 error if it changes).
   az identity federated-credential create -g $rg --identity-name id-github-deploy -n github-main-ids `
     --issuer https://token.actions.githubusercontent.com `
     --subject "repo:UNL-Aerospace-Experimental-Payloads@236658320/LoRa-Ground-Station@1454232747:ref:refs/heads/main" `
     --audiences api://AzureADTokenExchange
   $principalId = az identity show -g $rg -n id-github-deploy --query principalId -o tsv
   $rgId = az group show -n $rg --query id -o tsv
   # Contributor to deploy; RBAC Administrator because the template assigns roles to the Function App.
   az role assignment create --assignee-object-id $principalId --assignee-principal-type ServicePrincipal --role Contributor --scope $rgId
   az role assignment create --assignee-object-id $principalId --assignee-principal-type ServicePrincipal --role "Role Based Access Control Administrator" --scope $rgId
   ```

4. **GitHub repo settings** (Settings > Secrets and variables > Actions):
   - Secrets: `AZURE_CLIENT_ID` (`az identity show -g $rg -n id-github-deploy --query clientId -o tsv`), `AZURE_TENANT_ID`, `AZURE_SUBSCRIPTION_ID`
   - Variables: `AZURE_RESOURCE_GROUP` (optional: `DATA_READER_OBJECT_ID` = your `az ad signed-in-user show --query id -o tsv`, `AZURE_LOCATION`, `PROJECT_NAME`, `IOTHUB_SKU`)
5. **Deploy** by pushing to `main` or running the workflow manually.

## Deploying from your machine

```powershell
Get-Content azure/.env | Where-Object { $_ -match '^\s*([A-Z_]+)=(.*)$' } | ForEach-Object { Set-Item "env:$($Matches[1])" $Matches[2] }
az deployment group create -g $env:AZURE_RESOURCE_GROUP -n cloud-resources --parameters azure/infra/cloud_resources.bicepparam
```

## Notes

- The IoT Hub built-in endpoint only supports SAS keys, so `IOTHUB_EVENTS_CONNECTION` contains the hub's `service` key. Everything else uses managed identity or Entra sign-in.
- Azure SQL was dropped: westus and norwayeast block new SQL servers for this subscription, and the free SQL tier was only available in francecentral.
