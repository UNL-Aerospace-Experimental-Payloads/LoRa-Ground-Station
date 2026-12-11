using './cloud_resources.bicep'

// Values come from environment variables (see azure/example.env) so the same file works locally and in GitHub Actions.
param location = readEnvironmentVariable('AZURE_LOCATION', 'westus')
param projectName = readEnvironmentVariable('PROJECT_NAME', 'lorags')
param iotHubSku = readEnvironmentVariable('IOTHUB_SKU', 'F1')
param dataReaderObjectId = readEnvironmentVariable('DATA_READER_OBJECT_ID', '')
param dashboardAuthClientId = readEnvironmentVariable('DASHBOARD_AUTH_CLIENT_ID', '')

param deviceIds = {
  groundStation: readEnvironmentVariable('GROUND_STATION_DEVICE_ID', 'ground-station-esp32')
  hab: readEnvironmentVariable('HAB_DEVICE_ID', 'hab-teensy41')
}
