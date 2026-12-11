# Azure resources

```
HAB (Teensy 4.1) --LoRa 915 MHz--> Ground station (ESP32) --MQTT--> IoT Hub
IoT Hub --> Function: ingest_telemetry --> Table Storage (Telemetry) --> Flask dashboard (App Service)
Web app / you --> Function: send_command --> IoT Hub direct method --> ESP32 --LoRa--> HAB
Function: predict_landing (stub) reads recent HAB fixes from the Telemetry table
```

| Path | Purpose |
| --- | --- |
| [infra/cloud_resources.bicep](infra/cloud_resources.bicep) | IoT Hub (F1), storage account with the `Telemetry` table, Flex Consumption Function App, App Insights, dashboard web app (App Service F1) |
| [infra/cloud_resources.bicepparam](infra/cloud_resources.bicepparam) | Parameters, read from environment variables |
| [functions/](functions/) | Python v2 Azure Functions |
| [dashboard/](dashboard/) | Flask telemetry dashboard, run locally or hosted on App Service |
| [example.env](example.env) | Template for `azure/.env` |
| [../.github/workflows/deploy.yaml](../.github/workflows/deploy.yaml) | CI/CD: Bicep, device registration, function and dashboard publish |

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

## Telemetry dashboard

The Flask dashboard in [`dashboard/`](dashboard/) reads the `hab` partition with
`DefaultAzureCredential`; it does not use storage account keys. It shows the latest session,
live sensor charts and GPS track, lets you browse sessions from the selected history window,
and exports the selected session's stored table rows as CSV. Queries are limited to seven days
and 20,000 rows per request. The GPS flight track is interactive (pan, zoom, and click fixes for
details); it uses OpenStreetMap tiles. Tile requests reveal the viewed map area to OpenStreetMap,
but telemetry records are not sent to the map provider.

1. Copy `azure/example.env` to `azure/.env` and set `TELEMETRY_TABLE_ENDPOINT` and
   `TELEMETRY_TABLE_NAME` from the deployment outputs.
2. Set `DATA_READER_OBJECT_ID` to the Entra object ID for the user who will run the dashboard,
   then deploy the Bicep resources so that user receives the **Storage Table Data Reader** role.
   The role assignment is optional in Bicep and is not applied until the infrastructure is
   deployed again.
3. Sign in locally with `az login` as that user.
4. In PowerShell, create an environment and start the app:

   ```powershell
   py -3.12 -m venv azure\dashboard\.venv
   azure\dashboard\.venv\Scripts\python -m pip install -r azure\dashboard\requirements.txt
   azure\dashboard\.venv\Scripts\python azure\dashboard\app.py
   ```

5. Open <http://127.0.0.1:5000>.

Run the dashboard tests from PowerShell with:

```powershell
Push-Location azure\dashboard
.\.venv\Scripts\python -m unittest discover -s tests -v
Pop-Location
```

Run locally, the app binds to localhost and has no sign-in of its own. The hosted copy below
sits behind App Service Authentication.

The dashboard uses the table's inverted-time `RowKey` range to avoid scanning older history.
Malformed `RawPayload` JSON is logged and the record is still shown using any stored columns.

### Hosted dashboard

The same app is hosted at **<https://lorags-dash.azurewebsites.net>**
(`https://<PROJECT_NAME>-dash.azurewebsites.net`) on a free Linux App Service plan. (Static Web Apps isn't available: none of its regions are allowed by the
subscription's region policy.) It reads the table with its own managed identity, which Bicep grants
**Storage Table Data Reader**. App Service Authentication requires every request to sign in with a
University of Nebraska Microsoft account. Any account in the university tenant can view it;
accounts from other organizations and personal Microsoft accounts are rejected. The dashboard is
read-only, but it does show the payload's live GPS position, so share the link with that in mind.

The free plan allows 60 CPU minutes a day and sleeps when idle, so the first load after a quiet
period takes a few seconds. Each open tab with live updates on polls every 10 seconds, so close
spare tabs during long flights.

One-time setup, in PowerShell, signed in with `az login`:

1. Create the app registration used for sign-in. No client secret is needed.

   ```powershell
   $dashHost = "lorags-dash.azurewebsites.net"   # <PROJECT_NAME>-dash.azurewebsites.net
   $appId = az ad app create --display-name "LoRa Ground Station Dashboard" `
     --sign-in-audience AzureADMyOrg `
     --web-redirect-uris "https://$dashHost/.auth/login/aad/callback" `
     --enable-id-token-issuance true --query appId -o tsv
   az ad sp create --id $appId
   $appId
   ```

2. Add the printed client ID as the GitHub repo variable `DASHBOARD_AUTH_CLIENT_ID` (and in
   `azure/.env` for local deployments), then run the deploy workflow. The dashboard isn't
   deployed until this variable is set.

To limit the dashboard to specific people instead, turn on assignment and add them in the Azure
portal under **Microsoft Entra ID** > **Enterprise applications** > **LoRa Ground Station
Dashboard** > **Users and groups**:

```powershell
az ad sp update --id <DASHBOARD_AUTH_CLIENT_ID> --set appRoleAssignmentRequired=true
```

The underlying table can also be queried directly (requires the same Table Data Reader role):

```python
from azure.data.tables import TableClient
from azure.identity import DefaultAzureCredential

table = TableClient(endpoint="https://loragsst.table.core.windows.net/", table_name="Telemetry", credential=DefaultAzureCredential())
entities = table.query_entities("PartitionKey eq 'hab'")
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
   - Variables: `AZURE_RESOURCE_GROUP` (optional: `DATA_READER_OBJECT_ID` = your `az ad signed-in-user show --query id -o tsv`, `DASHBOARD_AUTH_CLIENT_ID` from [Hosted dashboard](#hosted-dashboard), `AZURE_LOCATION`, `PROJECT_NAME`, `IOTHUB_SKU`)
5. **Deploy** by pushing to `main` or running the workflow manually.

## Deploying from your machine

```powershell
Get-Content azure/.env | Where-Object { $_ -match '^\s*([A-Z_]+)=(.*)$' } | ForEach-Object { Set-Item "env:$($Matches[1])" $Matches[2] }
az deployment group create -g $env:AZURE_RESOURCE_GROUP -n cloud-resources --parameters azure/infra/cloud_resources.bicepparam
```

## Notes

- The IoT Hub built-in endpoint only supports SAS keys, so `IOTHUB_EVENTS_CONNECTION` contains the hub's `service` key. Everything else uses managed identity or Entra sign-in.
- Azure SQL was dropped: westus and norwayeast block new SQL servers for this subscription, and the free SQL tier was only available in francecentral.
