using './cloud_resources.bicep'

// Values come from environment variables (see azure/example.env) so the same file works locally and in GitHub Actions.
param location = readEnvironmentVariable('AZURE_LOCATION', 'westus')
param sqlLocation = readEnvironmentVariable('SQL_LOCATION', 'mexicocentral')
param projectName = readEnvironmentVariable('PROJECT_NAME', 'lorags')
param iotHubSku = readEnvironmentVariable('IOTHUB_SKU', 'F1')
param clientIpAddress = readEnvironmentVariable('SQL_CLIENT_IP', '')

param sqlAdmin = {
  login: readEnvironmentVariable('SQL_ADMIN_LOGIN')
  objectId: readEnvironmentVariable('SQL_ADMIN_OBJECT_ID')
  principalType: 'User'
}

param deviceIds = {
  groundStation: readEnvironmentVariable('GROUND_STATION_DEVICE_ID', 'ground-station-esp32')
  hab: readEnvironmentVariable('HAB_DEVICE_ID', 'hab-teensy41')
}
