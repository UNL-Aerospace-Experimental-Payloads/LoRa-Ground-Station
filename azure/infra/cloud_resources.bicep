metadata description = 'Cloud resources for the LoRa HAB ground station: IoT Hub, Table Storage for telemetry, a Flex Consumption Python Function App, and the telemetry dashboard web app.'

targetScope = 'resourceGroup'

type deviceIdsType = {
  @description('IoT Hub device ID for the ESP32 LoRa ground station (the only device with internet access).')
  groundStation: string

  @description('IoT Hub device ID for the Teensy 4.1 HAB flight computer. Its packets are forwarded by the ground station.')
  hab: string
}

@description('Azure region. The Azure for Students subscription restricts allowed regions (westus is allowed).')
param location string = resourceGroup().location

@description('Lowercase alphanumeric prefix for resource names. IoT Hub, Function App, and storage names must be globally unique, so change this if a deployment reports a name conflict.')
@minLength(3)
@maxLength(10)
param projectName string = 'lorags'

@description('IoT Hub tier. Only one F1 (free) hub is allowed per subscription.')
@allowed([
  'F1'
  'S1'
])
param iotHubSku string = 'F1'

@description('Optional Entra user object ID granted read access to the telemetry table (e.g. you, for the matplotlib web app). Shared-key access is disabled.')
param dataReaderObjectId string = ''

param deviceIds deviceIdsType = {
  groundStation: 'ground-station-esp32'
  hab: 'hab-teensy41'
}

@description('Client (application) ID of the Entra app registration used to sign in to the telemetry dashboard. The dashboard web app is only deployed when this is set, so it is never exposed without sign-in.')
param dashboardAuthClientId string = ''

@description('Python version for the Function App and the dashboard web app.')
param pythonVersion string = '3.12'

param tags { *: string } = {
  project: 'LoRa-Ground-Station'
}

var iotHubName = '${projectName}-iot'
var iotConsumerGroupName = 'functions'
var functionAppName = '${projectName}-func'
var storageAccountName = '${projectName}st'
var deploymentContainerName = 'app-package'
var telemetryTableName = 'Telemetry'
var deployDashboard = !empty(dashboardAuthClientId)
var dashboardAppName = '${projectName}-dash'

var roleIds = {
  iotHubDataContributor: '4fc6c259-987e-4a07-842e-c321cc9d413f'
  monitoringMetricsPublisher: '3913510d-42f4-4e42-8a64-420c390055eb'
  storageBlobDataOwner: 'b7e6dc6d-f1e8-4753-8033-0f276bb0955b'
  storageQueueDataContributor: '974c5e8b-45b9-4653-ba55-5f855dd0fb88'
  storageTableDataContributor: '0a9a7e1f-b9d0-4cc4-a60d-0319b160aaa3'
  storageTableDataReader: '76199698-9eea-4c19-bc75-cec21354c6b6'
}

resource logAnalytics 'Microsoft.OperationalInsights/workspaces@2023-09-01' = {
  name: '${projectName}-log'
  location: location
  tags: tags
  properties: {
    sku: {
      name: 'PerGB2018'
    }
    retentionInDays: 30
    // Caps ingestion so logging can't burn through student credit.
    workspaceCapping: {
      dailyQuotaGb: 1
    }
  }
}

resource appInsights 'Microsoft.Insights/components@2020-02-02' = {
  name: '${projectName}-appi'
  location: location
  tags: tags
  kind: 'web'
  properties: {
    Application_Type: 'web'
    WorkspaceResourceId: logAnalytics.id
    DisableLocalAuth: true
  }
}

resource iotHub 'Microsoft.Devices/IotHubs@2023-06-30' = {
  name: iotHubName
  location: location
  tags: tags
  sku: {
    name: iotHubSku
    capacity: 1
  }
  properties: {
    eventHubEndpoints: {
      events: {
        retentionTimeInDays: 1
        partitionCount: 2
      }
    }
    cloudToDevice: {
      maxDeliveryCount: 10
      defaultTtlAsIso8601: 'PT1H'
    }
    // With no custom routes, the fallback route is what delivers device messages to the built-in
    // 'events' endpoint that ingest_telemetry reads. If it is disabled, IoT Hub drops every message.
    routing: {
      fallbackRoute: {
        name: '$fallback'
        source: 'DeviceMessages'
        condition: 'true'
        endpointNames: [
          'events'
        ]
        isEnabled: true
      }
    }
  }
}

// IoT Hub's built-in endpoint isn't a declarable resource, so the parent can't be expressed with `parent`.
resource iotConsumerGroup 'Microsoft.Devices/IotHubs/eventHubEndpoints/ConsumerGroups@2023-06-30' = {
  #disable-next-line use-parent-property
  name: '${iotHub.name}/events/${iotConsumerGroupName}'
  properties: {
    name: iotConsumerGroupName
  }
}

// The built-in Event Hub-compatible endpoint only supports SAS auth, so the function reads it with the 'service' policy.
var iotServiceKey = filter(iotHub.listkeys().value, rule => rule.keyName == 'service')[0].primaryKey
var iotEventsConnectionString = 'Endpoint=${iotHub.properties.eventHubEndpoints.events.endpoint};SharedAccessKeyName=service;SharedAccessKey=${iotServiceKey};EntityPath=${iotHub.properties.eventHubEndpoints.events.path}'

resource storage 'Microsoft.Storage/storageAccounts@2024-01-01' = {
  name: storageAccountName
  location: location
  tags: tags
  kind: 'StorageV2'
  sku: {
    name: 'Standard_LRS'
  }
  properties: {
    minimumTlsVersion: 'TLS1_2'
    supportsHttpsTrafficOnly: true
    allowBlobPublicAccess: false
    allowSharedKeyAccess: false
    defaultToOAuthAuthentication: true
  }

  resource blobService 'blobServices' = {
    name: 'default'

    resource deploymentContainer 'containers' = {
      name: deploymentContainerName
    }
  }

  resource tableService 'tableServices' = {
    name: 'default'

    resource telemetryTable 'tables' = {
      name: telemetryTableName
    }
  }
}

resource functionPlan 'Microsoft.Web/serverfarms@2024-11-01' = {
  name: '${projectName}-plan'
  location: location
  tags: tags
  kind: 'functionapp'
  sku: {
    name: 'FC1'
    tier: 'FlexConsumption'
  }
  properties: {
    reserved: true
  }
}

resource functionApp 'Microsoft.Web/sites@2024-11-01' = {
  name: functionAppName
  location: location
  tags: tags
  kind: 'functionapp,linux'
  identity: {
    type: 'SystemAssigned'
  }
  properties: {
    serverFarmId: functionPlan.id
    httpsOnly: true
    siteConfig: {
      minTlsVersion: '1.2'
      appSettings: [
        {
          name: 'AzureWebJobsStorage__accountName'
          value: storage.name
        }
        {
          name: 'AzureWebJobsStorage__credential'
          value: 'managedidentity'
        }
        {
          name: 'APPLICATIONINSIGHTS_CONNECTION_STRING'
          value: appInsights.properties.ConnectionString
        }
        {
          name: 'APPLICATIONINSIGHTS_AUTHENTICATION_STRING'
          value: 'Authorization=AAD'
        }
        {
          name: 'IOTHUB_EVENTS_CONNECTION'
          value: iotEventsConnectionString
        }
        {
          name: 'IOTHUB_EVENTHUB_NAME'
          value: iotHub.properties.eventHubEndpoints.events.path
        }
        {
          name: 'IOTHUB_CONSUMER_GROUP'
          value: iotConsumerGroupName
        }
        {
          name: 'IOTHUB_HOSTNAME'
          value: iotHub.properties.hostName
        }
        {
          name: 'GROUND_STATION_DEVICE_ID'
          value: deviceIds.groundStation
        }
        {
          name: 'HAB_DEVICE_ID'
          value: deviceIds.hab
        }
        {
          name: 'TELEMETRY_TABLE_ENDPOINT'
          value: storage.properties.primaryEndpoints.table
        }
        {
          name: 'TELEMETRY_TABLE_NAME'
          value: telemetryTableName
        }
      ]
    }
    functionAppConfig: {
      deployment: {
        storage: {
          type: 'blobContainer'
          value: '${storage.properties.primaryEndpoints.blob}${deploymentContainerName}'
          authentication: {
            type: 'SystemAssignedIdentity'
          }
        }
      }
      scaleAndConcurrency: {
        maximumInstanceCount: 40
        instanceMemoryMB: 2048
      }
      runtime: {
        name: 'python'
        version: pythonVersion
      }
    }
  }
  dependsOn: [
    iotConsumerGroup
    storage::tableService::telemetryTable
  ]
}

var storageRoleIds = [
  roleIds.storageBlobDataOwner
  roleIds.storageQueueDataContributor
  roleIds.storageTableDataContributor
]

resource functionStorageRoles 'Microsoft.Authorization/roleAssignments@2022-04-01' = [
  for roleId in storageRoleIds: {
    name: guid(storage.id, functionApp.id, roleId)
    scope: storage
    properties: {
      roleDefinitionId: subscriptionResourceId('Microsoft.Authorization/roleDefinitions', roleId)
      principalId: functionApp.identity.principalId
      principalType: 'ServicePrincipal'
    }
  }
]

resource functionAppInsightsRole 'Microsoft.Authorization/roleAssignments@2022-04-01' = {
  name: guid(appInsights.id, functionApp.id, roleIds.monitoringMetricsPublisher)
  scope: appInsights
  properties: {
    roleDefinitionId: subscriptionResourceId('Microsoft.Authorization/roleDefinitions', roleIds.monitoringMetricsPublisher)
    principalId: functionApp.identity.principalId
    principalType: 'ServicePrincipal'
  }
}

// Lets the function invoke direct methods on the ground station (cloud -> ESP32 -> LoRa -> HAB commands).
resource functionIotHubRole 'Microsoft.Authorization/roleAssignments@2022-04-01' = {
  name: guid(iotHub.id, functionApp.id, roleIds.iotHubDataContributor)
  scope: iotHub
  properties: {
    roleDefinitionId: subscriptionResourceId('Microsoft.Authorization/roleDefinitions', roleIds.iotHubDataContributor)
    principalId: functionApp.identity.principalId
    principalType: 'ServicePrincipal'
  }
}

resource dataReaderTableRole 'Microsoft.Authorization/roleAssignments@2022-04-01' = if (!empty(dataReaderObjectId)) {
  name: guid(storage.id, dataReaderObjectId, roleIds.storageTableDataReader)
  scope: storage
  properties: {
    roleDefinitionId: subscriptionResourceId('Microsoft.Authorization/roleDefinitions', roleIds.storageTableDataReader)
    principalId: dataReaderObjectId
    principalType: 'User'
  }
}

// Telemetry dashboard: the Flask app in azure/dashboard on a free Linux App Service plan.
// Static Web Apps would be the usual choice, but none of its regions are allowed by this subscription's region policy.
resource dashboardPlan 'Microsoft.Web/serverfarms@2024-11-01' = if (deployDashboard) {
  name: '${projectName}-dash-plan'
  location: location
  tags: tags
  kind: 'linux'
  sku: {
    name: 'F1'
    tier: 'Free'
  }
  properties: {
    reserved: true
  }
}

resource dashboardApp 'Microsoft.Web/sites@2024-11-01' = if (deployDashboard) {
  name: dashboardAppName
  location: location
  tags: tags
  kind: 'app,linux'
  identity: {
    type: 'SystemAssigned'
  }
  properties: {
    serverFarmId: dashboardPlan.id
    httpsOnly: true
    siteConfig: {
      linuxFxVersion: 'PYTHON|${pythonVersion}'
      minTlsVersion: '1.2'
      ftpsState: 'Disabled'
      appCommandLine: 'gunicorn --bind=0.0.0.0 --timeout 120 app:app'
      appSettings: [
        {
          name: 'SCM_DO_BUILD_DURING_DEPLOYMENT'
          value: 'true'
        }
        {
          name: 'TELEMETRY_TABLE_ENDPOINT'
          value: storage.properties.primaryEndpoints.table
        }
        {
          name: 'TELEMETRY_TABLE_NAME'
          value: telemetryTableName
        }
      ]
    }
  }
}

// App Service Authentication: every request must be signed in with an account from this tenant.
// No client secret is configured, so sign-in uses ID tokens; the app registration must allow ID token issuance.
// To limit access to specific people, turn on "Assignment required" on the app's enterprise application (see azure/README.md).
resource dashboardAuth 'Microsoft.Web/sites/config@2024-11-01' = if (deployDashboard) {
  parent: dashboardApp
  name: 'authsettingsV2'
  properties: {
    platform: {
      enabled: true
    }
    globalValidation: {
      requireAuthentication: true
      unauthenticatedClientAction: 'RedirectToLoginPage'
      redirectToProvider: 'azureactivedirectory'
    }
    identityProviders: {
      azureActiveDirectory: {
        enabled: true
        registration: {
          clientId: dashboardAuthClientId
          openIdIssuer: '${environment().authentication.loginEndpoint}${tenant().tenantId}/v2.0'
        }
      }
    }
  }
}

resource dashboardTableRole 'Microsoft.Authorization/roleAssignments@2022-04-01' = if (deployDashboard) {
  name: guid(storage.id, dashboardAppName, roleIds.storageTableDataReader)
  scope: storage
  properties: {
    roleDefinitionId: subscriptionResourceId('Microsoft.Authorization/roleDefinitions', roleIds.storageTableDataReader)
    principalId: dashboardApp!.identity.principalId
    principalType: 'ServicePrincipal'
  }
}

output iotHubName string = iotHub.name
output iotHubHostName string = iotHub.properties.hostName
output functionAppName string = functionApp.name
output functionAppHostName string = functionApp.properties.defaultHostName
output telemetryTableEndpoint string = storage.properties.primaryEndpoints.table
output telemetryTableName string = telemetryTableName
output deviceIds deviceIdsType = deviceIds
output dashboardAppName string = deployDashboard ? dashboardAppName : ''
output dashboardUrl string = deployDashboard ? 'https://${dashboardAppName}.azurewebsites.net' : ''
